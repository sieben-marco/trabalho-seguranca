# AGENTS.md — Contexto e Regras do Projeto Smart Home IoT (BIBIFI / ESP-NOW)

Este arquivo concentra todas as decisões técnicas, restrições, mapa de hardware e o estado atual do projeto para continuidade imediata entre máquinas (Linux ↔ Windows 11) sem depender de serviços externos de memória.

---

## 1. Regras Obrigatórias de Trabalho

- **Git / GitHub:** **NUNCA** execute `git commit`, `git push`, `git merge` ou alterações em branches remotas sem autorização explícita do usuário.
- **Interface Web (`web.h`):** **Não altere o design visual** (Neumorphism Dark/Light/Auto, contraste dos botões, sincronização de estado) salvo pedido explícito. Os 4 arquivos `firmware/etapa*_hub_web*/web.h` devem permanecer idênticos entre si.
- **Estilo de código e textos:**
  - **Zero emojis** em firmwares (`.ino`/`.h`), scripts Python, respostas HTTP/JSON, logs Serial e documentação (`.md`).
  - Evite excesso de palavras em caixa alta (grito) e dicas explícitas de vulnerabilidades no frontend/enunciado.
  - Mantenha comunicação em português do Brasil, direta e técnica.
- **Segurança elétrica na bancada:** sempre lembre o usuário de **desconectar o jumper de `VBUS` (5V externo)** antes de plugar o cabo USB-C na XIAO #1 ou #2.

---

## 2. Objetivo do Projeto e Base Teórica

- **Formato final:** demonstração prática informal ao vivo (execução na bancada + exibição da evolução do código nos `.ino` com marcadores `>>> [`), sem vídeo gravado.
- **Artigo base:** *Understanding the How and the Why: Exploring Secure Development Practices through a Course Competition* (Fulton et al., ACM CCS '22 — metodologia BIBIFI: *Build It, Break It, Fix It*).
- **Conceitos demonstrados nas 4 etapas (foco exclusivo no protocolo ESP-NOW, sem bugs simples de código):**
  1. ***No Implementation* (Etapa 1):** Hub Web já possui RBAC correto, mas o rádio ESP-NOW trafega em **Broadcast e texto claro** (`1 byte`) — Sniffer lê o comando aberto e faz Replay/injeção pelo ar.
  2. ***Misunderstanding* (Etapa 2):** migração do ESP-NOW para **Unicast + AES-128** — demonstra que confidencialidade **não** garante autenticidade nem impede **Replay Attack verbatim**.
  3. ***Unintuitive* / Estado Volátil (Etapa 3):** adição de contador sequencial (`seq > ultimoSeq`) em RAM dentro do bloco AES — bloqueia Replay normal, mas é quebrado por ***Reset-to-Zero Replay*** ao reiniciar/desligar a Casa (`#1`).
  4. **Defesa Completa (Etapa 4):** **AES-128 + Nonce Aleatório (Desafio-Resposta)** com `esp_random()` (hardware), validade de 3 s e consumo imediato — imune a Replay normal **e** a reinicialização forçada.

---

## 3. Decisões de Arquitetura e o Porquê

### Por que migramos de 1× ESP8266/HTTP para 3× XIAO ESP32-C6 com Hub Web + ESP-NOW?
- **Problema encontrado na versão anterior HTTP pura (removida do working tree; preservada no histórico do Git):** em Wi-Fi WPA2 (`SoftAP`), cada cliente negocia sua própria chave de sessão (**PTK**) com contador anti-replay (**PN**), além do 3-way handshake **TCP**. Por isso, um sniffer no notebook não consegue capturar nem fazer replay cego de comandos enviados do celular/outro notebook.
- **Solução adotada (arquitetura em 2 saltos, como hubs IoT reais):**
  - **Salto 1 (Interface humana):** celular/PC acessa o painel web (`web.h`) hospedado na **XIAO #2 (Hub Web)** via Wi-Fi SoftAP (`SmartHome_IoT`, Canal 1, `192.168.4.1`).
  - **Salto 2 (Enlace IoT atacado):** a **XIAO #2** traduz cliques web em pacotes **ESP-NOW** no **Canal 1** para a **XIAO #1 (Casa/LEDs)**, recebendo `StatusMsg` de volta para atualizar a página web em tempo real.
  - **Atacante real:** a **XIAO #3 (Sniffer)** escuta o Canal 1 em modo promíscuo (`esp_wifi_set_promiscuous`) independentemente do Wi-Fi do celular, capturando Broadcast, Unicast e blocos AES cifrados e executando **Replay verbatim** real pelo ar.

### Por que tudo em `.ino` (C++/Arduino) em vez de MicroPython?
- No projeto de referência do professor (`/home/marco/dev/testes/tufts/ciberseguranca-robotica/`), o próprio sniffer precisou ser escrito em C++/Arduino porque o MicroPython não expõe o modo promíscuo do Wi-Fi (`esp_wifi_set_promiscuous`).
- Como nosso projeto não usa motor BLE LEGO nem leitor NFC, manter todas as 3 placas em `.ino` unifica a toolchain na Arduino IDE (sem `mpremote`/UiFlow2) e mantém código limpo por etapa para exibir ao vivo.

### Por que 4 etapas separadas em pastas (e não `#define` único)?
- O usuário preferiu subir o código específico de cada etapa na demonstração, tornando mais claro comparar os arquivos e exibir a evolução sem poluição de `#ifdef`.

### Por que multiplexação dos LEDs (125 Hz) e alarme intermitente de 700 ms?
- **Multiplexação (1 resistor compartilhado):** com 1 resistor no catodo comum, ligar LED Azul ($V_f \approx 2{,}9\text{V}$) e Vermelho ($V_f \approx 1{,}9\text{V}$) simultaneamente faz o Vermelho "roubar" a corrente e apagar o Azul. Solução: `Ticker` a `2 ms/slot` (`4 slots = 8 ms = 125 Hz`), regra *break-before-make* (nunca `D10` e `D9` em `HIGH` juntos) com rateio **75% Azul / 25% Vermelho** durante sobreposição para equilibrar brilho.
- **Alarme persistente (700 ms):** o antigo alarme fixo de 3 s apagava rápido demais. Agora, qualquer ataque ou login inválido faz o LED Vermelho piscar em ritmo moderado (**700 ms aceso / 700 ms apagado**) e **só desliga quando um `admin` faz login válido** em `POST /admin` (que envia `CMD_SILENCIAR = 'S'`).

### Por que não usamos o Relé 5V nem o Sensor de Som?
- O relé (`SONGLE SRD-05VDC-SL-C`) exige bobina 5V e, sem lâmpada AC ligada, é muito menos visível em sala do que os 2 LEDs na protoboard.
- O sensor de som (`MH` com trimpot) sofre falsos disparos com ruído ambiente e não acrescenta conceito de segurança à demonstração.

### Por que removemos erros simples de código e o legado ESP8266?
- A pedido do professor e do usuário, removemos erros simples de programação (como a falta de `return;`) para concentrar a demonstração exclusivamente nas vulnerabilidades e defesas do **protocolo ESP-NOW**.
- Os arquivos antigos da ESP8266 (`legado_esp8266/`, `ataques/`, `docs/2_enunciado_para_os_colegas.md` e `docs/circuito.*`) foram removidos do *working tree* na branch `feature/simplificar-codigo`, pois já estão preservados no histórico do Git.

---

## 4. Hardware, Pinagem, MACs Reais e Alimentação

### Placas e papéis
- **3× Seeed Studio XIAO ESP32-C6** (2 possuem pinos soldados; 1 não possui):
  - **XIAO #1 (Casa / Protoboard — com pinos):** MAC STA **`b4:3a:45:8a:0a:88`** (`{ 0xB4, 0x3A, 0x45, 0x8A, 0x0A, 0x88 }`).
  - **XIAO #2 (Hub Web — com pinos):** MAC STA **`b4:3a:45:8a:02:2c`** (`{ 0xB4, 0x3A, 0x45, 0x8A, 0x02, 0x2C }`).
  - **XIAO #3 (Sniffer — sem pinos soldados):** ligada direto no PC pelo cabo **USB-C** (Monitor Serial da Arduino IDE, `115200 baud`, fim de linha *Newline* ou *NL & CR*).
- **1× NodeMCU ESP8266 LoLin V3** (cabo Micro-USB): usada **apenas como fonte 5V** para a protoboard enquanto só há 1 cabo USB-C disponível.

### Pinagem na XIAO #1 (tudo na fileira lateral esquerda — mesma do `GND`)
- **`D10` (`GPIO 18`):** Anodo (perna maior) do **LED Azul** (Luz Principal). *(Não é pino de strapping; SPI não é usado.)*
- **`D9` (`GPIO 20`):** Anodo (perna maior) do **LED Vermelho** (Alarme Intermitente 700 ms). *(Não é pino de strapping.)*
- **`GND`:** Catodos (pernas menores) dos 2 LEDs juntos passando por **1 resistor (220Ω–470Ω)** até o barramento azul `-` (`GND` comum).
- Todos os sketches configuram a antena cerâmica interna via `#ifdef WIFI_ENABLE` (`GPIO3 = LOW`, `GPIO14 = LOW`).

### Alimentação com 1 Cabo USB-C + 1 Cabo Micro-USB
Na **NodeMCU ESP8266 LoLin V3** *(antena no topo, Micro-USB embaixo — fileira esquerda, a do `A0`)*:
- **2º pino (`G`)** → Trilho Azul `-` (`GND`) da protoboard → `GND` de XIAO #1 e XIAO #2.
- **3º pino (`VU`, 5V da USB)** → Trilho Vermelho `+` (`5V`) da protoboard → `VBUS` de XIAO #1 e XIAO #2.
- **12º pino (`EN`) ↔ 14º pino (`G`):** jumper curto desliga o chip ESP8266 (modo *shutdown*, ~0,33 mA pelo pull-up 10 kΩ, zero interferência Wi-Fi), mantendo 5V no `VU`.
- **Nunca** alimentar via `3V3` entre placas, **nunca** encostar `VU` em `G`, e **nunca** plugar USB-C na XIAO #1 ou #2 com o jumper `VBUS` conectado.
- Nas **Etapas 3 e 4**, para simular corte de energia da Casa (`#1`), puxar/recolocar o jumper `VBUS` da XIAO #1 (ou apertar o botão `R` dela).

### Credenciais e Ambiente Arduino IDE
- **Wi-Fi SoftAP (XIAO #2):** SSID `SmartHome_IoT`, senha `12345678`, Canal `1`, IP `192.168.4.1`.
- **Painel Web:** Convidado `/`, Admin `/admin` (`admin` / `123`).
- **Chave AES-128 (Etapas 2, 3 e 4):** `SmartHome2026Key` (16 bytes) + assinatura interna `"SH26"` (4 bytes).
- **Arduino IDE (importante!):** instalar pacote **`esp32 by Espressif Systems` versão `3.3.8`** (evitar `4.0.0`, que migrou para Mbed TLS 4.0 e pode exigir troca de `<mbedtls/aes.h>` para `psa/crypto.h`). Selecionar placa **`XIAO_ESP32C6`**, `USB CDC On Boot: Enabled`, zero bibliotecas externas necessárias.

---

## 5. Mapa de Arquivos e Estado Atual (Onde Paramos)

### Estrutura em `firmware/`
- `firmware/0_mostra_mac/` — utilitário para ler MAC STA (já rodado nas placas `#1` e `#2`).
- `firmware/sniffer_espnow/` — **XIAO #3**, grava 1 vez só; oculta retornos `STATUS_CASA`/`RESP_NONCE` por padrão (`a` alterna), comandos `l`, `<n>`, `<n> xK`, `u`, `c`, `m`, `v`, `k <n>`, botão `BOOT`.
- `firmware/etapa1_casa/` + `firmware/etapa1_hub_web/` — Etapa 1 (ESP-NOW Broadcast em texto claro, RBAC do Hub corrigido).
- `firmware/etapa2_casa_aes/` + `firmware/etapa2_hub_web_aes/` — Etapa 2 (ESP-NOW Unicast com AES-128, vulnerável a Replay verbatim).
- `firmware/etapa3_casa_contador/` + `firmware/etapa3_hub_web_contador/` — Etapa 3 (AES-128 + `seq` em RAM, vulnerável a Reset-to-Zero).
- `firmware/etapa4_casa_nonce/` + `firmware/etapa4_hub_web_nonce/` — Etapa 4 (AES-128 + Nonce Desafio-Resposta `esp_random()`, seguro).

### Documentação principal
- `README.md` — visão geral, mapa de arquivos, pinagem e instruções de gravação.
- `docs/3_guia_do_seu_grupo_e_circuito.md` — guia completo de montagem na protoboard, alimentação com 1 USB-C, roteiro da demonstração prática e cola de comandos do Sniffer.
- `docs/1_analise_artigo_e_fundamentacao.md` — relação teórica com Fulton et al. (CCS '22).

### Ponto exato onde paramos (2026-12-02)
- **Branch ativa:** `feature/marcar-evolucao-seguranca` (criada a partir da `develop` após PR #5).
- **Já concluído e validado:** legado ESP8266 removido, erro simples da falta de `return;` removido, painel web ajustado (placeholder `"Digite o superusuário"`, fix de scroll mobile `100dvh`, preservação do último evento ao silenciar alarme), delimitadores `>>> [` / `<<< [` da evolução de segurança adicionados nos 8 `.ino` (Etapas 1–4), todos os sketches com os **MACs reais** das placas `#1` e `#2` e validados via compilação e simulação end-to-end em C++ (`g++ -std=c++17 -Wall -Wextra`, 0 warnings, 0 violações de `D10==HIGH && D9==HIGH`, Etapas 1–4 passando).
- **Próximos passos na bancada (no Windows 11):**
  1. Instalar `esp32 by Espressif Systems` **`3.3.8`** na Arduino IDE e selecionar **`XIAO_ESP32C6`** (no Windows 11 aparece direto como porta `COMx`).
  2. Gravar `firmware/sniffer_espnow/sniffer_espnow.ino` na **XIAO #3** (uma única vez).
  3. Gravar e testar em sequência as **Etapas 1, 2, 3 e 4** nas **XIAO #1** e **XIAO #2** seguindo `docs/3_guia_do_seu_grupo_e_circuito.md`.
