**Novidade:** menos stutter ao andar e girar a câmera.

Na v1.0, as cópias de quadro e a conversão de cor 10-bit rodavam na CPU: quatro passadas de 33 MB por quadro, uns 8 ms em média e mais de 60 ms nos picos. Na v1.1 elas rodam na GPU, no mesmo comando do LSFG. O frame generation continua igual: 30 quadros reais + 30 gerados = 60 fps.

Mudanças:
- Cópias e conversões na GPU (`native/m3b3/gpucopy.inc`). Para voltar às cópias na CPU, crie a pasta `/data/ps5-fg/switches/cpucopy` pelo FTP.
- Melhorias do ps5-mvfg mais recente incorporadas ao código, sem o menu dentro do jogo.
- Logs agora em `/data/ps5-fg/logs/` e o relatório em `/data/ps5-fg/report.zip`. O script de FTP do README já usa o caminho novo.

Configuração recomendada, igual à anterior: **Quality + FG: teto 1620p (75%)** junto com **Frame generation: liberar 2 GiB de memoria**.

`ff16-fg-60.elf` SHA-256: `77f910ce7eca36fa817458f4755a6f8566cb2d0e457d01d5b6c608423cdb53e5`

Instruções completas no [README](https://github.com/jrrj67/ff16-fg60#readme).
