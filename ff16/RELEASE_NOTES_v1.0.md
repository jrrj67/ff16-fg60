Primeira versão do frame generation LSFG para FINAL FANTASY XVI (PPSA10665 v01.003.004) no PS5 Pro, firmware 13.60: modo Qualidade travado em 30 fps reais, com o LSFG gerando até 60.

**Como usar**
1. Coloque o `PPSA10665.xml` no PS Patch System e ative só **Frame generation: liberar 2 GiB de memoria** e **Quality + FG: teto 1620p (75%)**. Esse teto é o recomendado: foi o mais estável a 60 fps no PS5 Pro.
2. Copie seu próprio `Lossless.dll` (Lossless Scaling 3.2.2.0) para `/data/ps5-lsfg/`.
3. Envie o `ff16-fg-60.elf` antes de abrir o jogo e use o modo Qualidade.

Instruções completas no [README](https://github.com/jrrj67/ff16-fg60#readme).

SHA-256 do `ff16-fg-60.elf`: `41f97f0c0687b81db9aa9dbd280ed482e47ee289f1980b1d9f6dc84366098f2f`

Baseado no [ps5-mvfg](https://github.com/Swordpdf/ps5-mvfg) (GPL-3.0).
