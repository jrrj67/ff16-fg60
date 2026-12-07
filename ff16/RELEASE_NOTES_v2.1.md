# FF16 FG 60 - v2.1 (menos ghosting em viradas rápidas)

- **Viradas rápidas de câmera:** a GPU mede o giro da câmera a cada quadro e alinha os dois quadros antes da rede. A rede, que trabalha em 512x288 e não alcançava viradas grandes, agora só resolve o que sobra. No simulador, o erro numa virada de 400 px caiu de 0,108 (v2) para 0,009, e numa virada com profundidade de 0,075 para 0,013.
- **Movimento por região:** 16x9 regiões medem o próprio deslocamento (chão perto anda mais que o fundo), e cada pixel escolhe a melhor estimativa.
- **Modo repouso:** o FG pausa quando o PS5 avisa que vai dormir e volta sozinho ao acordar (ideia e flags do LPZ-Framegen v1.3.5).
- **Sempre 60 fps:** nenhuma pausa nas viradas. A pausa nos picos da v2.0.1 continua.

Testado pelo dono: 16 min sem crash, jogo a 29,6 fps e geração a 29,0 (98% dos quadros gerados).

Configuração: só **Frame generation: liberar 600 MiB de memoria** no XML, modo Qualidade. Para voltar ao comportamento da v2: `/data/ps5-fg/switches/mh-classic`.
