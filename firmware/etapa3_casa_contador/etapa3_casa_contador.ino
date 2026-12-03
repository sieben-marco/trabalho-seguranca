/*
 * ============================================================================
 * Etapa 3 — XIAO #1 (Casa / Protoboard): AES-128 + Contador Sequencial em RAM
 * ============================================================================
 * Placa na Arduino IDE: Seeed Studio XIAO ESP32C6 (core esp32 by Espressif 3.x)
 *
 * Pinagem (tudo na fileira lateral do GND):
 *   - D10 (GPIO 18) -> Anodo do LED Azul (Luz Principal)
 *   - D9  (GPIO 20) -> Anodo do LED Vermelho (Alarme intermitente 700 ms)
 *   - GND           -> Catodos juntos via 1 resistor compartilhado
 *
 * Segurança ativa:
 *   - Bloco AES-128 (16B): [0]=cmd | [1..4]=seq | [5..8]="SH26" | [9..15]=rand
 *   - Bloqueia Replay normal: exige `seq > ultimoSeq` (dispara alarme 700 ms).
 *
 * Vulnerabilidade didática (Reset-to-Zero Replay):
 *   - `ultimoSeq` fica apenas em memória RAM! Ao apertar RESET (ou desconectar
 *     e reconectar o jumper VBUS) da Casa #1, `ultimoSeq` volta a 0 e um pacote
 *     capturado antes (ex.: seq=2) volta a ser aceito (2 > 0), apagando a luz!
 * ============================================================================
 */

#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <mbedtls/aes.h>
#include <Ticker.h>
#include <string.h>

// ====================== CONFIGURAÇÃO (PREENCHA O MAC) ======================
static const uint8_t CANAL_WIFI = 1;
// Cole aqui o MAC STA da XIAO #2 (Hub Web), descoberto com 0_mostra_mac.ino:
static uint8_t HUB_MAC[6] = { 0xB4, 0x3A, 0x45, 0x8A, 0x02, 0x2C };

// Chave AES-128 (16 bytes) — deve ser IDÊNTICA na XIAO #2 (Hub Web)
static const uint8_t CHAVE_AES[16] = {
  'S','m','a','r','t','H','o','m','e','2','0','2','6','K','e','y'
};
static const uint8_t MAGIC_TAG[4] = { 'S', 'H', '2', '6' };
// ===========================================================================

static const int PIN_LUZ_AZUL    = D10; // GPIO 18
static const int PIN_ALARME_VERM = D9;  // GPIO 20

static const unsigned long INTERVALO_PISCA_ALARME_MS = 700;
static const unsigned long INTERVALO_MUX_MS          = 2;
static const uint8_t       SLOTS_MUX                 = 4;

static const uint8_t CMD_ON        = 'L';
static const uint8_t CMD_OFF       = 'D';
static const uint8_t CMD_ALARME    = 'A';
static const uint8_t CMD_SILENCIAR = 'S';

struct __attribute__((packed)) StatusMsg {
  uint8_t tipo;        // 'T' (0x54)
  uint8_t luzAcesa;    // 0 ou 1
  uint8_t alarmeAtivo; // 0 ou 1
  char evento[48];
};

struct RxPkt {
  uint8_t src[6];
  uint8_t data[64];
  uint8_t len;
};

static const uint8_t RX_Q_N = 12;
static volatile uint8_t rxHead = 0;
static volatile uint8_t rxTail = 0;
static RxPkt rxQueue[RX_Q_N];

static Ticker muxTicker;
static volatile bool luzAcesa = true;
static volatile bool alarmeAtivo = false;
static volatile unsigned long alarmeInicioMs = 0;
static uint8_t slotMux = 0;

// >>> [Segurança - Etapa 3: Início] Estado do contador anti-replay em RAM
// Armazena o último número de sequência aceito; por ficar na RAM, volta a 0 se a Casa reiniciar.
// Contador em memória RAM (zera ao reiniciar a placa!)
static uint32_t ultimoSeq = 0;
// <<< [Segurança - Etapa 3: Fim]

static void configurarAntenaInterna() {
#ifdef WIFI_ENABLE
  pinMode(WIFI_ENABLE, OUTPUT);
  digitalWrite(WIFI_ENABLE, LOW);
  delay(10);
#endif
#ifdef WIFI_ANT_CONFIG
  pinMode(WIFI_ANT_CONFIG, OUTPUT);
  digitalWrite(WIFI_ANT_CONFIG, LOW);
#endif
}

static void aesDecifrar16(const uint8_t in[16], uint8_t out[16]) {
  mbedtls_aes_context ctx;
  mbedtls_aes_init(&ctx);
  mbedtls_aes_setkey_dec(&ctx, CHAVE_AES, 128);
  mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_DECRYPT, in, out);
  mbedtls_aes_free(&ctx);
}

static void atualizarSaidaLeds() {
  bool querAzul = luzAcesa;
  bool querVermelho = alarmeAtivo &&
    (((millis() - alarmeInicioMs) / INTERVALO_PISCA_ALARME_MS) % 2 == 0);

  if (querAzul && querVermelho) {
    if (slotMux == 0) {
      digitalWrite(PIN_LUZ_AZUL, LOW);
      digitalWrite(PIN_ALARME_VERM, HIGH);
    } else {
      digitalWrite(PIN_ALARME_VERM, LOW);
      digitalWrite(PIN_LUZ_AZUL, HIGH);
    }
    slotMux = (slotMux + 1) % SLOTS_MUX;
  } else if (querAzul) {
    digitalWrite(PIN_ALARME_VERM, LOW);
    digitalWrite(PIN_LUZ_AZUL, HIGH);
    slotMux = 0;
  } else if (querVermelho) {
    digitalWrite(PIN_LUZ_AZUL, LOW);
    digitalWrite(PIN_ALARME_VERM, HIGH);
    slotMux = 0;
  } else {
    digitalWrite(PIN_LUZ_AZUL, LOW);
    digitalWrite(PIN_ALARME_VERM, LOW);
    slotMux = 0;
  }
}

static void dispararLedAlarme() {
  if (!alarmeAtivo) {
    alarmeInicioMs = millis();
  }
  alarmeAtivo = true;
}

static void desligarLedAlarme() {
  alarmeAtivo = false;
}

static void enviarStatus(const char* evento) {
  StatusMsg st = {};
  st.tipo = 'T';
  st.luzAcesa = luzAcesa ? 1 : 0;
  st.alarmeAtivo = alarmeAtivo ? 1 : 0;
  strncpy(st.evento, evento, sizeof(st.evento) - 1);
  esp_now_send(HUB_MAC, (const uint8_t*)&st, sizeof(st));
}

static void onEspNowRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  if (!info || !data || len <= 0) return;
  uint8_t next = (rxHead + 1) % RX_Q_N;
  if (next == rxTail) return;
  RxPkt& pkt = rxQueue[rxHead];
  memcpy(pkt.src, info->src_addr, 6);
  uint8_t copyLen = len > (int)sizeof(pkt.data) ? (uint8_t)sizeof(pkt.data) : (uint8_t)len;
  memcpy(pkt.data, data, copyLen);
  pkt.len = copyLen;
  rxHead = next;
}

static void processarPacote(const RxPkt& pkt) {
  if (pkt.len != 16) {
    dispararLedAlarme();
    Serial.printf("[Bloqueado] Pacote fora do formato AES (%uB).\n", pkt.len);
    enviarStatus("[Bloqueado] Pacote fora do formato AES-128");
    return;
  }

  uint8_t claro[16];
  aesDecifrar16(pkt.data, claro);

  // >>> [Segurança - Etapa 3: Início] Validação do contador sequencial dentro do bloco AES
  // Novo layout inclui seq nos bytes 1..4; bloqueia Replay normal (seq <= ultimoSeq), mas zera no reset.
  // Layout Etapa 3: [0]=cmd | [1..4]=seq | [5..8]="SH26" | [9..15]=aleatório
  if (memcmp(claro + 5, MAGIC_TAG, 4) != 0) {
    dispararLedAlarme();
    Serial.println("[Bloqueado] Assinatura AES inválida (pacote adulterado/forjado).");
    enviarStatus("[Bloqueado] Pacote AES adulterado ou sem chave");
    return;
  }

  uint32_t seq = 0;
  memcpy(&seq, claro + 1, sizeof(seq));

  if (seq <= ultimoSeq) {
    dispararLedAlarme();
    Serial.printf("[Bloqueado] Replay Attack detectado (seq=%lu <= ultimoSeq=%lu).\n",
                  (unsigned long)seq, (unsigned long)ultimoSeq);
    enviarStatus("[Bloqueado] Replay detectado (seq antigo)");
    return;
  }
  ultimoSeq = seq;
  // <<< [Segurança - Etapa 3: Fim]

  uint8_t cmd = claro[0];
  if (cmd == CMD_ON) {
    luzAcesa = true;
    Serial.printf("[Etapa 3 - Casa] Comando válido (seq=%lu): LIGAR\n", (unsigned long)seq);
    enviarStatus("Luz acesa (AES + contador valido)");
  } else if (cmd == CMD_OFF) {
    luzAcesa = false;
    Serial.printf("[Etapa 3 - Casa] Comando válido (seq=%lu): APAGAR\n", (unsigned long)seq);
    enviarStatus("Luz apagada (AES + contador valido)");
  } else if (cmd == CMD_ALARME) {
    dispararLedAlarme();
    Serial.printf("[Etapa 3 - Casa] Alarme disparado (seq=%lu)\n", (unsigned long)seq);
    enviarStatus("[Alerta] Tentativa bloqueada no Hub");
  } else if (cmd == CMD_SILENCIAR) {
    if (alarmeAtivo) {
      desligarLedAlarme();
      Serial.printf("[Etapa 3 - Casa] Alarme silenciado (seq=%lu)\n", (unsigned long)seq);
      enviarStatus("");
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(250);

  pinMode(PIN_LUZ_AZUL, OUTPUT);
  pinMode(PIN_ALARME_VERM, OUTPUT);
  atualizarSaidaLeds();
  muxTicker.attach_ms(INTERVALO_MUX_MS, atualizarSaidaLeds);

  configurarAntenaInterna();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(CANAL_WIFI, WIFI_SECOND_CHAN_NONE);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[Erro] Falha ao inicializar ESP-NOW");
    return;
  }

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, HUB_MAC, 6);
  peer.channel = 0;
  peer.ifidx   = WIFI_IF_STA;
  peer.encrypt = false;
  esp_now_add_peer(&peer);

  esp_now_register_recv_cb(onEspNowRecv);

  Serial.println("\n[Etapa 3 - Casa] Pronta (AES-128 + Contador em RAM, ultimoSeq=0).");
  enviarStatus("Casa online (Etapa 3 - AES + contador)");
}

void loop() {
  while (rxTail != rxHead) {
    RxPkt pkt = rxQueue[rxTail];
    rxTail = (rxTail + 1) % RX_Q_N;
    processarPacote(pkt);
  }
  delay(2);
}
