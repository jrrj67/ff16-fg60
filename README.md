# FINAL FANTASY XVI a 60 fps no PS5 Pro (v2)

Frame generation para FINAL FANTASY XVI. O jogo roda no modo Qualidade a 30 fps reais e o gerador cria os quadros intermediários até 60 fps.

**Novidade da v2:** o gerador agora é o **MihawkGen**, a rede neural do [LPZ-Framegen](https://github.com/Lilpez/LPZ-Framegen) (Mihawk, GPL-3.0-or-later), no lugar do LSFG. Nos testes no PS5 Pro ele fica entre 59 e 60 fps. A v1.1 com LSFG continua em `ff16/bin/ff16-fg-60-v1.1-lsfg.elf`.

Esta versão é um port do [ps5-mvfg](https://github.com/Swordpdf/ps5-mvfg) (GPL-3.0) feito especificamente para este jogo. A v1 não tem menu dentro do jogo: os ajustes são feitos pelo XML. O README original do ps5-mvfg está em [docs/README-ps5-mvfg.md](docs/README-ps5-mvfg.md) e descreve recursos que este port não usa.

> [!IMPORTANT]
> **Configuração recomendada: ative "Quality + FG: teto 1620p (75%)" junto com "Frame generation: liberar 2 GiB de memoria".**
> Nos testes no PS5 Pro, foi a combinação mais estável, com 60 fps ao andar. Sem teto, a GPU fica sem folga para o frame generation e o fps oscila entre 45 e 59. O teto de 1800p foi menos estável.

## Requisitos

| Item | Versão testada |
|---|---|
| Console | PS5 Pro com jailbreak |
| Firmware | 13.60 |
| Jogo | PPSA10665, v01.003.004 |
| TV | 60 Hz, sem VRR, HDR desligado no sistema |
| PS Patch System | [illusionyy/ps-patch-system](https://github.com/illusionyy/ps-patch-system) |
| Lossless Scaling | Sua própria cópia do `Lossless.dll` (3.2.2.0) em `/data/ps5-lsfg/` |

O `Lossless.dll` não vem neste repositório nem no ELF. Ele é de um software pago, então copie o seu. Na v2 o gerador não usa mais o LSFG, mas o payload ainda confere se o arquivo está lá antes de carregar.

## Instalação

1. Copie `ff16/PPSA10665.xml` para a pasta de patches do PS Patch System.
2. Ative estes dois patches e deixe os outros desligados:
   - **Frame generation: liberar 2 GiB de memoria**
   - **Quality + FG: teto 1620p (75%)** (recomendado: o mais estável a 60 fps no PS5 Pro)
3. No jogo, escolha o modo **Qualidade**.
4. Envie `ff16/bin/ff16-fg-60.elf` pelo seu loader de payload antes de abrir o jogo.

## O que cada patch faz

| Patch | Efeito |
|---|---|
| Frame generation: liberar 2 GiB de memoria | Diminui o pool de memória que o jogo reserva no boot, para sobrar espaço para o driver Vulkan e as texturas do LSFG. |
| **Quality + FG: teto 1620p (75%) (recomendado)** | Limita só o teto da resolução dinâmica do modo Qualidade. Isso dá à GPU a folga de que o LSFG precisa ao andar. **É a configuração recomendada: foi a mais estável nos testes, com 60 fps no PS5 Pro.** |
| Quality + FG: teto 1440p (67%) | Teto mais baixo, com mais folga para a GPU quando a câmera gira rápido. Use no lugar do 1620p se sentir stutter nos giros. Se o mínimo da resolução dinâmica do jogo for maior, o mínimo vale. |
| Quality + FG: teto 1800p (83%) | Teto mais alto. Fica mais nítido, mas foi menos estável que o de 1620p nos testes. |
| Performance 1440p / 1080p fixo, Quality 1080p fixo 60 | Patches de resolução fixa sem frame generation, da primeira fase do projeto. |

## Como funciona

### v2: MihawkGen

- Os 40 passes do MihawkGen (redução para 512x288, rede recorrente de 4 níveis, warp/blend final em 4K e nitidez RCAS) rodam pelo driver Vulkan do port. O código está em `native/m3b3/mihawk/` e `native/m3b3/mihawk.inc`.
- A apresentação é em pipeline: o quadro gerado e o real de um frame vão para a GPU, e os dois flips acontecem quando o frame seguinte do jogo chega. Isso custa um frame de latência (~33 ms) e tira a CPU da espera pela GPU, que dividia a fila com o jogo.
- O envio para a GPU roda numa thread própria, porque o envio do driver só retorna quando a GPU termina.
- O payload registra 6 buffers de tela nossos (3 pares). O par reescrito saiu da tela três frames antes, então não há espera por ele. Isso usa ~64 MB a mais de memória de vídeo que a v1.1.
- Para voltar à apresentação sem pipeline, crie a pasta `/data/ps5-fg/switches/no-pipeline` pelo FTP.

### Base comum

- O payload engancha `sceAgcDcbSetFlip` e `RegisterBuffers2` do jogo e registra buffers próprios de 4K para os quadros gerados.
- Os buffers do jogo são 2:10:10:10, mesmo em SDR. A GPU converte para 8 bits antes do LSFG e devolve o resultado em 10 bits.
- Desde a v1.1, todas as cópias de quadro e as conversões rodam na GPU, no mesmo comando do LSFG (`native/m3b3/gpucopy.inc`). Na v1 elas rodavam na CPU e causavam stutter ao girar a câmera. Para voltar às cópias na CPU, crie a pasta `/data/ps5-fg/switches/cpucopy` pelo FTP.
- A estimativa de movimento do LSFG roda em 0,5 de escala (`G6_FLOW_SCALE`) para caber no orçamento de 16,6 ms.
- Os logs ficam em `/data/ps5-fg/logs/` (`ps5-lsfg-run.txt` e `ps5-drv-err.txt`).

O código específico deste port está em `native/m3b3/lsfg_test.cpp`, `native/m3b3/loop_label_paced.inc` e `native/one/`.

## Pegar os logs para debug

Os logs ficam em `/data/ps5-fg/logs/` no console (a v1.0 usava `/data/ps5-framegen-logs/`). O resumo completo também fica em `/data/ps5-fg/report.zip`. Este script de PowerShell baixa todos por FTP para a pasta `ff16-logs` na sua Área de Trabalho. Troque o IP em `$ps5` pelo do seu PS5 e a porta pela do seu servidor FTP, se for outra.

```powershell
$ps5="192.168.0.146:2121";$h="ftp://$ps5/data/ps5-fg/logs/";$d="$env:USERPROFILE\Desktop\ff16-logs";mkdir $d -Force|Out-Null;"ps5-fg-loader.txt","ps5-fg-loader-prev.txt","ps5-worker.txt","ps5-lsfg-run.txt","ps5-lsfg-stdout.txt","ps5-lsfg-step.txt","ps5-lsfg-dbg.txt","ps5-lsfg-heap.txt","ps5-lsfg-agc.txt","ps5-chain.txt","ps5-hang.txt","ps5-timing.txt","ps5-drv-err.txt"|%{curl.exe -s -o "$d\$_" "$h$_";$_}
```

A lista de arquivos é fixa porque o servidor FTP do console não aceita listagem (`NLST`). Os que não existirem na sessão ficam vazios ou não são criados. Os mais úteis são `ps5-lsfg-run.txt` (fps real e gerado), `ps5-fg-loader.txt` (início do payload) e `ps5-drv-err.txt` (erros do driver Vulkan).

## Build

```sh
. toolchain/env.sh
G6_MULTIGEN=0 G6_INLINE=0 G6_MVFG=0 native/m3b3/setup.sh
native/m3b3/build-lsfg.sh
cp /tmp/g6mod/lsfg/mod-native.elf native/one/v60/vk.bin
SF_POOL_BYTES=0x50000000 VARIANT=60 V60_ANY=1 TESTER=1 bash native/one/build.sh
```

O resultado é `ps5-fg-60-tester.elf`, copiado para `ff16/bin/ff16-fg-60.elf`.

## Limitações conhecidas

- Testado apenas em PS5 Pro, firmware 13.60, versão 01.003.004 do jogo. Outras versões do jogo mudam os endereços.
- Pode haver um pouco de ghosting em movimentos rápidos, que é comum em frame generation sem vetores de movimento.
- Com HDR ligado não foi testado.

## Licença

GPL-3.0, a mesma do ps5-mvfg.
