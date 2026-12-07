# FF16 FG 60 - v2.0.1 (correção de crashes)

Corrige os crashes depois de alguns minutos de jogo: em cenas pesadas, combate, voltando do menu, carregando áreas e ao abrir o mapa.

- **Heap do jogo intocado:** o módulo pegava blocos pequenos de memória do heap do próprio jogo, que já é quase cheio. Com o tempo, o jogo ficava sem memória e caía no próprio código. Agora todos esses blocos vêm de uma área de 32 MB nossa.
- **Pausa nos picos:** quando um frame do jogo demora mais de 70 ms (mapa, menu, carregamento), o FG para de gerar por ~2 s e mostra só os frames reais. Era nesses picos que o jogo era derrubado ao abrir o mapa. Para desligar: `/data/ps5-fg/switches/no-hitch-pause`.
- **Registro de crashes:** cada crash é gravado em `/data/ps5-fg/logs/ps5-crash-history.txt`, sem apagar os anteriores.

Testado pelo dono: 6,5 min com 15 aberturas de mapa/menu/carregamento, sem crash, ~60 fps.

Configuração recomendada: só **Frame generation: liberar 600 MiB de memoria** no XML, no modo Qualidade. Se o FG não iniciar, use a de 1 GiB. O ghosting é o mesmo da v2.
