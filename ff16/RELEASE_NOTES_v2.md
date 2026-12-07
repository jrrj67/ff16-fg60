**Novidade:** o frame generation agora usa o **MihawkGen**, a rede neural do [LPZ-Framegen](https://github.com/Lilpez/LPZ-Framegen) (Mihawk, GPL-3.0-or-later), no lugar do LSFG. Nos testes no PS5 Pro, 59 a 60 fps.

Mudanças:
- MihawkGen portado para o driver Vulkan do port (`native/m3b3/mihawk/`, `native/m3b3/mihawk.inc`).
- Apresentação em pipeline: os flips de um frame acontecem quando o frame seguinte chega, então a CPU não espera mais a GPU. Custa um frame de latência (~33 ms). Para desligar, crie a pasta `/data/ps5-fg/switches/no-pipeline` pelo FTP.
- Envio para a GPU numa thread separada.
- 6 buffers de tela nossos em vez de 4, para não esperar a tela liberar um buffer. Usa ~64 MB a mais de memória de vídeo.
- Logs de diagnóstico novos em `ps5-timing.txt` (frames lentos) e `ps5-lsfg-run.txt` (linha `pipeline`).

A v1.1 com LSFG continua disponível como `ff16-fg-60-v1.1-lsfg.elf`.

O `Lossless.dll` 3.2.2.0 ainda precisa estar em `/data/ps5-lsfg/`: o gerador não usa mais o LSFG, mas o payload confere o arquivo antes de carregar.

Configuração recomendada: só **Frame generation: liberar 2 GiB de memoria**, no modo Qualidade, sem teto de resolução. Os tetos do XML eram para o LSFG da v1.1.

`ff16-fg-60.elf` SHA-256: `63df815e914827493297d310e83d5483f288a1c209f93796583d94abe67366e6`

Instruções completas no [README](https://github.com/jrrj67/ff16-fg60#readme).
