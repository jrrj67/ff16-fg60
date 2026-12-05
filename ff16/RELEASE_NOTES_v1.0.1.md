**Novidade:** opção **Quality + FG: teto 1440p (67%)** no `PPSA10665.xml`.

Ela dá mais folga à GPU quando a câmera gira rápido, que é onde o frame generation ainda pode engasgar. Se sentir stutter nos giros, use-a no lugar do teto 1620p, sempre junto com **Frame generation: liberar 2 GiB de memoria**. Se o mínimo da resolução dinâmica do jogo for maior que 1440p, o jogo usa o mínimo, então não há risco.

A recomendação padrão continua sendo o teto 1620p (75%). O `ff16-fg-60.elf` é o mesmo da v1.0 (SHA-256 `41f97f0c0687b81db9aa9dbd280ed482e47ee289f1980b1d9f6dc84366098f2f`).

Também nesta versão: script de PowerShell no README para baixar os logs por FTP.

Instruções completas no [README](https://github.com/jrrj67/ff16-fg60#readme).
