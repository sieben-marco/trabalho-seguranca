/*
 * ============================================================================
 * Etapa 4 — XIAO #1 (Casa / Protoboard): AES-128 + Nonce Aleatório (Seguro!)
 * ============================================================================
 * Placa na Arduino IDE: Seeed Studio XIAO ESP32C6 (core esp32 by Espressif 3.x)
 *
 * Pinagem (tudo na fileira lateral do GND):
 *   - D10 (GPIO 18) -> Anodo do LED Azul (Luz Principal)
 *   - D9  (GPIO 20) -> Anodo do LED Vermelho (Alarme intermitente 700 ms)
 *   - GND           -> Catodos juntos via 1 resistor compartilhado
 *
 * Protocolo Desafio-Resposta (imune a Replay E a Reset-to-Zero):
 *   1. Hub (#2) envia '?' (1 byte) solicitando desafio.
 *   2. Casa (#1) sorteia um Nonce de 32 bits por hardware (`esp_random()`),
 *      ativa validade de 3 segundos e responde { 'N', nonce }.
 *   3. Hub (#2) cifra [cmd | nonce | "SH26" | random[7]] em AES-128 e envia.
 *   4. Casa (#1) valida "SH26", prazo e `nonce == noncePendente` e QUEIMA o
 *      nonce imediatamente após o uso. Mesmo após RESET/queda de energia,
 *      `nonceAtivo` nasce `false` e qualquer Replay antigo continua bloqueado!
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
// >>> [Segurança - Etapa 4: Início] Validade do desafio Nonce
// Define prazo máximo (3 s) para o Hub responder ao desafio sorteado pela Casa.
static const unsigned long NONCE_TTL_MS              = 3000;
// <<< [Segurança - Etapa 4: Fim]

static const uint8_t CMD_ON        = 'L';
static const uint8_t CMD_OFF       = 'D';
static const uint8_t CMD_ALARME    = 'A';
static const uint8_t CMD_SILENCIAR = 'S';
// >>> [Segurança - Etapa 4: Início] Mensagens do protocolo Desafio-Resposta
// Comando '?' solicita um Nonce novo; NonceResp devolve o desafio de 32 bits ao Hub.
static const uint8_t CMD_REQ_NONCE = '?';

struct __attribute__((packed)) NonceResp {
  uint8_t tipo;   // 'N' (0x4E)
  uint32_t nonce;
};
// <<< [Segurança - Etapa 4: Fim]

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

// >>> [Segurança - Etapa 4: Início] Estado do Nonce de uso único
// Substitui o contador da Etapa 3: nasce inativo (false) após reset, eliminando Reset-to-Zero.
// Estado do Nonce aleatório (nasce inativo mesmo após RESET!)
static bool nonceAtivo = false;
static uint32_t noncePendente = 0;
static unsigned long nonceExpiraEm = 0;
// <<< [Segurança - Etapa 4: Fim]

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

// >>> [Segurança - Etapa 4: Início] Geração do desafio Nonce por hardware
// Sorteia 32 bits via esp_random(), ativa validade de 3 s e envia o desafio ao Hub.
static void responderDesafioNonce() {
  uint32_t novo = esp_random();
  if (novo == 0) novo = 1;
  noncePendente = novo;
  nonceAtivo = true;
  nonceExpiraEm = millis() + NONCE_TTL_MS;

  NonceResp resp = {};
  resp.tipo = 'N';
  resp.nonce = novo;
  esp_now_send(HUB_MAC, (const uint8_t*)&resp, sizeof(resp));
  Serial.printf("[Etapa 4 - Casa] Novo Nonce sorteado: 0x%08lX (valido por 3s)\n",
                (unsigned long)novo);
}
// <<< [Segurança - Etapa 4: Fim]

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
  // >>> [Segurança - Etapa 4: Início] Atendimento ao pedido de desafio ('?')
  // Quando o Hub envia '?', a Casa sorteia e devolve um Nonce novo antes de aceitar comandos.
  // Passo 1 do Desafio-Resposta: Hub solicita um Nonce novo
  if (pkt.len == 1 && pkt.data[0] == CMD_REQ_NONCE) {
    responderDesafioNonce();
    return;
  }
  // <<< [Segurança - Etapa 4: Fim]

  if (pkt.len != 16) {
    dispararLedAlarme();
    Serial.printf("[Bloqueado] Pacote fora do formato AES (%uB).\n", pkt.len);
    enviarStatus("[Bloqueado] Pacote fora do formato AES-128");
    return;
  }

  uint8_t claro[16];
  aesDecifrar16(pkt.data, claro);

  // >>> [Segurança - Etapa 4: Início] Validação do Nonce e queima imediata (uso único)
  // Exige Nonce ativo, dentro do prazo e idêntico ao sorteado; invalida-o logo após uso (imune a Replay e reset).
  // Layout Etapa 4: [0]=cmd | [1..4]=nonce | [5..8]="SH26" | [9..15]=aleatório
  if (memcmp(claro + 5, MAGIC_TAG, 4) != 0) {
    dispararLedAlarme();
    Serial.println("[Bloqueado] Assinatura AES inválida (pacote adulterado/forjado).");
    enviarStatus("[Bloqueado] Pacote AES adulterado ou sem chave");
    return;
  }

  uint32_t nonceRecebido = 0;
  memcpy(&nonceRecebido, claro + 1, sizeof(nonceRecebido));

  bool dentroDoPrazo = ((long)(millis() - nonceExpiraEm) < 0);
  if (!nonceAtivo || !dentroDoPrazo || nonceRecebido != noncePendente) {
    dispararLedAlarme();
    Serial.printf("[Bloqueado] Replay Attack detectado (nonce=0x%08lX invalido/expirado).\n",
                  (unsigned long)nonceRecebido);
    enviarStatus("[Bloqueado] Replay detectado (Nonce invalido)");
    return;
  }

  // Queima o Nonce imediatamente (uso único!)
  nonceAtivo = false;
  noncePendente = 0;
  // <<< [Segurança - Etapa 4: Fim]

  uint8_t cmd = claro[0];
  if (cmd == CMD_ON) {
    luzAcesa = true;
    Serial.printf("[Etapa 4 - Casa] Comando válido (nonce=0x%08lX): LIGAR\n", (unsigned long)nonceRecebido);
    enviarStatus("Luz acesa (AES + Nonce valido)");
  } else if (cmd == CMD_OFF) {
    luzAcesa = false;
    Serial.printf("[Etapa 4 - Casa] Comando válido (nonce=0x%08lX): APAGAR\n", (unsigned long)nonceRecebido);
    enviarStatus("Luz apagada (AES + Nonce valido)");
  } else if (cmd == CMD_ALARME) {
    dispararLedAlarme();
    Serial.printf("[Etapa 4 - Casa] Alarme disparado (nonce=0x%08lX)\n", (unsigned long)nonceRecebido);
    enviarStatus("[Alerta] Tentativa bloqueada no Hub");
  } else if (cmd == CMD_SILENCIAR) {
    if (alarmeAtivo) {
      desligarLedAlarme();
      Serial.printf("[Etapa 4 - Casa] Alarme silenciado (nonce=0x%08lX)\n", (unsigned long)nonceRecebido);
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

  Serial.println("\n[Etapa 4 - Casa] Pronta (AES-128 + Nonce Desafio-Resposta, imune a Reset).");
  enviarStatus("Casa online (Etapa 4 - AES + Nonce)");
}

void loop() {
  while (rxTail != rxHead) {
    RxPkt pkt = rxQueue[rxTail];
    rxTail = (rxTail + 1) % RX_Q_N;
    processarPacote(pkt);
  }
  delay(2);
}
