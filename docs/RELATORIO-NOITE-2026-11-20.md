# Relatório da noite de 19 para 20/11/2026

Trabalho feito sem o celular e sem commits. Tudo está na árvore de trabalho, sem commit, sobre `b256c40`.

- **Cadeia de shaders:** congelada como pedido. `vk_android_build.py --version` continua `45cedbd878f7` e nenhum arquivo da cadeia mudou.
- **APK de teste:** compilado com tudo o que foi feito hoje, em `android/app/out/swap2-native-test.apk`, com cópia em `output/noite-2026-11-20/swap2-native-test-noite-2026-11-20.apk`. O log está em `output/build/gradle-noite-2026-11-20.log`. Os avisos de compilação são antigos, nenhum é de hoje.
- **APK assinado 0.2.0-beta:** não foi feito. Ele precisa de um commit limpo (sem `+dirty`), e eu não podia fazer commit. Os passos estão no fim.

## Tarefa 1: bibliotecas de shaders

| Jogo | Resultado | Onde ficou |
|---|---|---|
| **Pokopia** `0400A3A01EE4C000` | **131.410 de 131.426** compilados. Os 16 que falham são pixel shaders com a tabela de saltos BRX c1, os mesmos do Hyrule. 172.617 módulos válidos no spirv-val, 6.033 MB. Terminou às 02:52 de 20/11 (umas 11 h em três rodadas) | `D:\Torrents\PPP ROM\0400A3A01EE4C000-work\vklib-cache\v-45cedbd878f7`; manifesto em `dm/games/0400A3A01EE4C000/vk_delta.tsv` (novo) |
| Pokopia: os 253 suspeitos | São os resultados gravados entre 21:04 e 21:06 de 18/11, quando as dlls do patch do Yoshi estavam na pasta do tradutor (lista em `~/xl-test/ppp-window-keys.txt`). Apaguei e recompilei: **saíram idênticos, byte a byte**. As cópias antigas estão em `~/ppp-vklib/suspect-backup` | — |
| **Yoshi** `0400245021D2C000` | Já estava pronta (18/11). Publiquei o manifesto: 133.154 shaders, 36.048 não compilados (SURED/SUATOM com handle no banco 3). A correção de cor fica para a próxima versão da cadeia | `<pasta do jogo>\0400245021D2C000-work\vklib-cache\v-45cedbd878f7`; `dm/games/0400245021D2C000/vk_delta.tsv` (novo) |
| **Hyrule Warriors** `04003F40232DE000` | Biblioteca pronta desde antes. Falta mandar o pacote de teste para o celular | lista do celular |

- **Notas atualizadas:** as dos dois jogos (Pokopia e Yoshi) e a nota compartilhada `shaders-45cedbd878f7.md`.
- **Espaço:** o drive D está com **26 GB livres**.

## Tarefa 2: portes dos outros ports

Busquei as três referências de novo:
- Banana: v0.3.44 e v0.3.45 são novas.
- DroidPlay: `main` até `8115593e`.
- Erick: duas branches novas de pesquisa.

**Portado:**
| Item | Origem | Chave |
|---|---|---|
| Redução min/max do sampler; um sampler de comparação continua fazendo média | Banana 02d081a2 | — |
| Cópia de profundidade com escala desenhada quando não há BLIT_DST (e confere BLIT_SRC) | Banana a4a64a03 | `DM_VK_DEPTH_COPY_DRAW` |
| Shuffle vira ShuffleXor no driver Qualcomm V@07xx (patch de SPIR-V no host) | DroidPlay 8115593e | `DM_VK_SHUFFLE_XOR` (ligado só no V@07xx) |
| Avisa quando o driver customizado não carregou de verdade | Banana PR 409 | — |
| Prova do remapeamento de memória posicionada (PanVK/Mali), com recuo para o alias | Banana v0.3.44 | `DM_VK_REMAP_PROBE` |
| Leitura do pool de texturas copiada antes da varredura (memória sem cache na Mali) | ideia do DroidPlay c1abc57d | `DM_VK_POOL_SNAP` |
| Relatório de memória do driver por tipo de objeto (para o tablet Mali-G720) | DroidPlay 151f1557 | `DM_VK_MEMREPORT=1` |
| Bug nosso: `pw_save` fechava o arquivo duas vezes em erro | Banana v0.3.44 | — |
| Linhas de diagnóstico na Mali: vertex shader que escreve memória, passe com mais de 8 camadas | DroidPlay | — |
| **Tempo de GPU por draw**: ranking dos 32 mais caros com as chaves, o compute do mesh somado ao draw dele, somas por pixel shader e por mesh | Erick, `vka_gprof.c` (MIT), generalizado | `DM_VK_GPUPROF_DRAWS=1` |
| Tick do timestamp medido (driver com `timestampPeriod` errado, Turnip T30) | Banana 5e4212d1 | `DM_VK_TS_TICK` |
| Prepare em exFAT, cartão SD ou USB: cópia que ignora chmod/utime recusados | Banana #360 | — |
| DLC colocada no .nup depois do Prepare ganha o seu link | Banana #410, adaptado | — |

**Pulado, com o motivo:**
- **Já temos:** reuso de faixas do pool de descritores (642b59ec), views sRGB de texturas em bloco (2488a937) e criação do dispositivo fora da thread de UI.
- **Não se aplica ao nosso desenho:**
  - memória global crua na Mali (70f0a476): não temos gate por fabricante;
  - primeiro timestamp gravado pela GPU (930e44b8): não temos esse relatório;
  - espera de gate no present (9ecc1f83 / 328301a2): não temos gates;
  - crash da v0.3.45: está no `site_select`, que nunca portamos.
- **Grande demais ou fora dos meus arquivos:**
  - level-of textures (a83d73a6): precisa do `nvn_tex.c` e de mudanças profundas no cache de texturas. É o próximo candidato para as sombras distantes do Mario Tennis;
  - bilinear no shader para D32/R32F no Xclipse (764111d6): os nossos módulos amostram por arrays bindless;
  - Mali VS como fragment e divisão de mais de 8 camadas (4e6105e5 / a72a85c5): só os diagnósticos;
  - despejo de pipelines com scratch (151f1557): só o relatório de memória;
  - Fast FP16 no Turnip: é um botão de tela (a interface é do GPT);
  - salvar para o usuário certo (388): não temos multiusuário;
  - checagem de RomFS do Fire Emblem (417): não temos o `RomfsCheck`.
- **UNUSED_COLOR / ATTACHMENT_PARTS do Erick:** o próprio A/B dele mediu −0,13 ms e −0,02 ms, ou seja, ruído. O UNUSED_COLOR ainda pede variantes novas de pipeline. Melhor medir antes com o tempo por draw.

A tabela completa está na seção "Ported / skipped table" de `frag-ports.md`, no scratchpad da sessão. O conteúdo já entrou na documentação.

## Tarefa 3: mesh no Adreno sem mesh shader nativo

A análise completa está em `ANALISE-MESH-ADRENO-2026-11-20.md` (fora do repositório: ficou no PC Windows).

**O que a análise achou:**
- O custo está no compute do mesh: 7,9 ms, mais 2,3 ms dos passos do controlador. Os draws que puxam os vértices custam só 1 a 2,4 ms.
- **Todos os 500 programas mesh e 18 dos 20 task do Zelda têm grupos de 32 invocações.** No Adreno o compute roda em waves de 64, então metade das lanes fica parada.
- O tradutor já mantém cada warp na sua metade de 32. Por isso dá para pôr dois grupos por wave sem mexer em nenhuma operação de subgroup.
- A tentativa de 15/11 perdeu porque cada grupo segurava 8 a 13 KB de memória compartilhada. Com as saídas diretas é cerca de 2 KB, então vale medir de novo.
- Os 3,5 ms do fork do Erick não são comparáveis: Adreno 840, 720p e densidade de folhagem cortada para 75 % / 50 %.

**O que foi implementado, tudo desligado por padrão e só no host:**
- `DM_VK_MESH_PACK=1|2`: reescreve cada módulo task/mesh para grupos de 64 com dois grupos do programa por wave, e despacha metade dos grupos.
  - `DM_VK_MESH_PACK_ADDS=1` empacota também os 25 módulos com atomic add.
  - `DM_VK_MESH_PACK_CHECK=<n>` confere no celular a saída empacotada contra a original, palavra por palavra.
- `DM_VK_MESH_FUSE_TASK=1`: as fases 1 e 2 do controlador num só dispatch, um dispatch e uma barreira a menos por draw com task.
- `DM_VK_MESH_CPU=1`: num draw direto sem task, a CPU escreve o bloco de informações, sem o dispatch do controlador.

**Testes offline:**
- `t_android_meshpack`: 518 dos 520 computes do Zelda empacotados, todos válidos no spirv-val.
- lavapipe: 14 de 14 dispatches empacotados iguais palavra por palavra.

**Ganho esperado (estimativa):** −1,5 a −3,5 ms com o pack, −0,3 a −0,7 ms com o FUSE_TASK e −0,1 a −0,4 ms com o CPU. A varanda está em 38-40 ms de GPU, e 30 fps pede 33 ms. Isso sozinho provavelmente **não chega** aos 30 fps.

**Próximo passo:** rodar todos os computes de mesh de um passe antes de o passe abrir. Precisa de um lookahead no `vka_exec.c` e de um orçamento de memória de saída. As mudanças que dependem da cadeia (saída compacta/indexada e grupos de 64 já no build da biblioteca) estão desenhadas no documento.

## Tarefa 4: SGSR2 / FSR 3.1

**Passo A, feito por completo:**
- Veio do Banana `eden/v0.3.45` o `vka_dlss.c`: FSR 1, GSR2 de 3 passes com a afinação m2 e os passos de clareza de movimento, e a cópia de codificação.
- Veio também o `vka_fsr3.c` com `fsr3/`, `dm/third_party/fidelityfx-fsr3` e `dm/tools/fsr3_shaders.py`, e os shaders em `gsr2/`, com LICENSE e NOTICE.
- **O padrão agora é o modo 3 (GSR2)**, com o recuo 4 → 2 → 1. `DM_VK_DLSS=1` devolve o bilinear.
- **Star Fox claro demais: causa achada e corrigida.** A cor é NVN `0x38` (RGBA8 sRGB, que o replay guarda como UNORM) e a saída é RGBA16F. O blit copiava os valores ainda codificados para a saída em float.
  - Agora a cor é lida pela view que decodifica, e uma saída sRGB é gravada codificada.
  - Também corrigido o `nvnDlssNetworkResize`, que era ignorado: a rede de 1920x1080 é redimensionada para 768x432.
- **Não portado:** as linhas do launcher (`DlssTune.java`), porque a interface é do GPT. Os modos estão só nas chaves de ambiente.
- **Ainda por corrigir:** o comentário do `dm/games/0400E88025B1A000/game.tsv`, linhas 23-24, cita um botão de upscaler do launcher que não temos. Não mexi porque o `game.tsv` pode entrar no digest dos inputs do perfil. Conferir antes de editar.

**Passo B, desligado por padrão e testado só no PC:**
- `DM_VK_NDSR_CAM_LOG=<quadros>` registra:
  - o bloco de 0x3500 bytes: a view nas linhas 0-2 e a projeção nas linhas 7-10;
  - a posição da câmera e os termos de jitter;
  - se a profundidade é invertida;
  - qual D32F foi escolhida.

  É limitado ao build `e0f3ccfa…` do `main`. **O layout não está conferido por desmontagem.** Ele vem da semântica do NX2navi e do Lichii, e por isso é só diagnóstico até o log do celular confirmar.
- **O movimento:** `vka_tsr_cam.h` calcula `prev_VP × inverse(VP)` em double, e `fsr/ndsr_tsr.comp` converte profundidade em movimento. No lavapipe o resultado bate com a referência da CPU.
- **O histórico zera** em troca de tamanho, de profundidade, em quadro pulado ou em corte de câmera.
- `DM_VK_NDSR=gsr2` roda o GSR2 no slot do NDSR, sem jitter, e cai para o EASU quando falta alguma coisa.
- O gancho em `OP_SET_RT` (`vka_exec.c`) que informa a profundidade foi aplicado.

**Passo C:** só desenho, na seção "Step C design" de `frag-upscalers.md`, no scratchpad.
- **Medir primeiro o LSFG que já temos, como base**, nas mesmas cenas.
- Depois, um protótipo de extrapolação nossa com os vetores do Passo B (1-2 ms estimados).
- A interpolação do FSR 3.1 só se essa falhar; o custo dela no Adreno é desconhecido.

## Testes no PC

| Teste | Resultado |
|---|---|
| Testes C do host (WSL; gcc com ASan/UBSan, porque o clang do WSL não tem o runtime de ASan) | **24 de 25** `t_android_*` passam, incluindo os 7 novos: dlss, tsr_cam, meshpack, t2tpath, tstick, driverpath e spvpatch. O `t_android_input` falha no link (`-lm` com gcc no Linux), problema antigo e não de hoje |
| `test_docs` | 11/11 OK |
| `test_env_switches.py`, `env_switches.py --check`, `docs_patches.py --check`, `docs_symptoms.py --check` | OK |
| `test_pack_android` | 3/3 OK (inclui o teste novo do exFAT) |
| Suíte Python inteira no Windows | 1.117 testes: 28 falhas e 145 erros. Conferi os próximos ao trabalho de hoje: são todos coisas só do Windows (privilégio de symlink, WinError 193/1314, mover arquivos, ferramentas Java/Mac ausentes, fuzz_corpus, nsp_mac, pso_offline, romfs_*). Não rodei uma linha de base no HEAD, então a comparação é pela mensagem de cada falha, não por contagem |
| Extras dos agentes | `test_ndsr_tsr.py` (WSL), `tsr_spv.py --check`, spirv-val nos 11 headers do FSR 3.1, lavapipe (movimento do TSR, pack do mesh) |
| Não rodado | `fsr3_shaders.py --check` contra o SDK (pede `FIDELITYFX_SDK` com um checkout 1.1.4); `make run` inteiro (tem testes só de Mac) |

## Arquivos por item, para aprovar os commits

1. **Bibliotecas (Tarefa 1):**
   - `dm/games/0400A3A01EE4C000/vk_delta.tsv` e `dm/games/0400245021D2C000/vk_delta.tsv` (novos);
   - em `dm/games/0400A3A01EE4C000/README.md` e `dm/games/0400245021D2C000/README.md`, só a linha "Shader library" e a linha "Library published".
2. **exFAT e DLC depois do Prepare (Tarefa 2, feitos por mim):** `scripts/pack_android.py`, `dm/tools/tests/test_pack_android.py`, `android/app/src/main/java/dev/nxnative/android/Pack.java` (o `addedAfter`).
3. **Portes de estabilidade e diagnóstico (Tarefa 2):**
   - Novos: `vka_t2tpath.h`, `vka_depthcopy.h`, `vka_depthcopy_spv.h`, `vka_tstick.h`, `vka_driverpath.h`, `vka_remap_probe.h`, `vka_memreport.h` e, em `dm/host/tests/`, `t_android_t2tpath.c`, `t_android_tstick.c`, `t_android_driverpath.c`, `t_android_spvpatch_shx.h`.
   - Alterados: `vka.h`, `vka_dev.c`, `vka_tex.c`, `vka_draw.c`, `vka_driver.c`, `vka_spvpatch.c/.h`, `vka_shader.c`, `vka_pso.c`, `vka_gprof.c` (tempo por draw) e `dm/host/tests/t_android_spvpatch.c`.
   - Em `vka_exec.c`, os hunks do `ports-hooks.patch` (cópia de profundidade desenhada e tick medido).
   - No `dm/host/tests/Makefile`, os blocos t2tpath, tstick, driverpath e a dependência `spvpatch_shx`.
4. **Upscalers (Tarefa 4):**
   - Novos: `vka_dlss.c`, `vka_dlss.h`, `vka_dlss_fsr.h`, `vka_fsr3.c`, `fsr3/`, `gsr2/`, `fsr/dlss_*.comp`, `fsr/dlss_srgb.h`, `fsr/ndsr_tsr.comp`, `fsr/ndsr_noop.comp`, `fsr/tsr_spv.py`, `vka_ndsr_tsr_spv.h`, `vka_tsr_cam.h`, `selftest/tsr_lvp.c`, `dm/third_party/fidelityfx-fsr3/`, `dm/tools/fsr3_shaders.py`, `dm/tools/tests/test_ndsr_tsr.py`, `dm/host/tests/t_android_dlss.c`, `t_android_tsr_cam.c`.
   - Alterados: `vka_ndsr.c/.h`, `dm/gfx/nvn/hle_nvn.c` (seção DLSS e `nvnDlssNetworkResize`), `dm/gfx/nvn/nvn_obj.h` (`p_dlss_t2t`).
   - Em `vka_exec.c`: o `#include "vka_dlss.h"`, a função `dlss_eval` inteira e o gancho em `OP_SET_RT`.
   - No Makefile, os blocos dlss e tsr_cam.
   - `dm/tools/docs_patches.py` (a linha `k_tsr_cam`) e `docs/agents/game-patches.md`.
5. **Mesh (Tarefa 3):**
   - Novos: `vka_mesh_pack.h`, `vka_mesh_packcheck_spv.h`, `selftest/mesh_packcheck.comp`, `dm/host/tests/t_android_meshpack.c`, `t_android_meshpack_lvp.c`.
   - Alterados: `vka_mesh.inc`, `selftest/mesh_control.comp`, `vka_mesh_control_spv.h`, `vka_mesh_selftest.inc`.
   - No Makefile, o bloco meshpack.
   - Local, não versionado: `docs/ANALISE-MESH-ADRENO-2026-11-20.md`.
6. **Documentação comum, com trechos de vários itens:**
   - `docs/reference/{rendering,shaders,memory,frame-rate}.md` e `docs/agents/symptoms.md` (regenerado, 877 sintomas);
   - `docs/env_switches.tsv`: 47 linhas novas, `DM_VK_NDSR` e `DM_VK_PLACED_PROBE` alterados, e mais 6 linhas que já faltavam no HEAD (`DM_CRA_LIB`, `DM_FPS_DECOUPLE`, `DM_NRO_COLLECT_J`, `DM_NRO_DIR`, `DM_VK_BC_RT`, `DM_VK_WB_FOLLOW`);
   - `android/NOTICE.md`, `NOTICE.md` e `dm/third_party/README.md`;
   - as notas do Zelda, Star Fox, Fire Emblem e Mario Tennis.

   Se preferir um commit por item, separe pelos títulos de cada entrada.

Marquei com `git add -N`, só para o verificador de chaves enxergá-los: `vka_dlss.c`, `vka_fsr3.c`, `vka_memreport.h` e `t_android_meshpack.c`.

## Lista do celular (manhã)

Tudo no POCO F7 Ultra, com o APK de teste de hoje.

1. **Instalar** `output/noite-2026-11-20/swap2-native-test-noite-2026-11-20.apk` (com.swap2native.test).
2. **Pokopia:**
   - Mandar a biblioteca nova, 6 GB: `D:\Torrents\PPP ROM\0400A3A01EE4C000-work\vklib-cache\v-45cedbd878f7\dmsh_vk.lib` vai para o pacote, em `shaders/v-45cedbd878f7/`.
   - Conferir que inicia e **passa da parada antes da Poké Ball** (o compute `19391de31e77a42b` agora vem sem os helpers de escala).
3. **Yoshi:** mandar a biblioteca (2 GB) para o pacote de teste e conferir que inicia. A cor continua estourada, como esperado.
4. **Hyrule Warriors:** mandar o pacote de teste (`Switch2/Work/04003F40232DE000/test-pack`) e iniciar.
5. **Portes:**
   - Num jogo qualquer, procurar no log:
     - `guest placed memory: passed guest-buffer map/remap`. Se der falso negativo, `DM_VK_REMAP_PROBE=0`;
     - a linha do `GPU time:` do tick medido;
     - a linha do driver customizado mapeado (com o Turnip).
   - Nenhuma linha `sampler reduction … not applied`.
   - No tablet Mali-G720 com o Zelda: `DM_VK_MEMREPORT=1`.
6. **Mesh na varanda do Link e em Hyrule Field:**
   - **Selftest:** `NXHOST_VK_SELFTEST=1 DM_VK_MESH_SELFTEST=1 DM_VK_MESH_PACK=2 DM_VK_MESH_FUSE_TASK=1`.
   - **Correção na varanda:** `DM_VK_MESH_PACK=2 DM_VK_MESH_PACK_CHECK=4`, sem `[RED] … differ` e com a folhagem igual.
   - **Desempenho:** `android_bench.py --runs 3` com as variantes `base`, `pack` (`PACK=1`), `pack+fuse` (com `FUSE_TASK=1,CPU=1`) e `fuse`.
   - **Perfil:** `DM_VK_GPUPROF=300 DM_VK_GPUPROF_DRAWS=1` para o ranking por draw, com o mesh atribuído.
   - **Atomic adds:** repetir com `DM_VK_MESH_PACK_ADDS=1`, perto do espantalho.
   - **Estabilidade:** 3 a 5 minutos andando em Hyrule Field, sem `DEVICE_LOST`.
   - **Para adotar o PACK por padrão:** a correção sem diferença e pelo menos 1 ms a menos de GPU na varanda.
7. **DLSS no Star Fox e no Fire Emblem:**
   - Padrão (GSR2). Esperar `DLSS network resized to 768x432` e `colour NVN format 0x38 … sRGB: read decoded`, sem `rectangles past the textures`.
   - **O brilho tem de estar correto.**
   - Depois `DM_VK_DLSS=2`, `1` e `4`: o mesmo brilho em todos.
   - No FE, comparar o ghosting das unidades e o tempo de GPU de cada modo.
8. **SGSR2 no slot do NDSR do Zelda:**
   - Primeiro `DM_VK_NDSR_CAM_LOG=10` na varanda, com a câmera parada e depois girando.
     - A view tem de ser ortonormal e a projeção não pode mudar com a câmera parada (sem jitter).
     - Esperar `P[3][2] = -1`, profundidade invertida e um candidato D32F.
   - Depois, com o preset de cena 540p para a saída de 1152p, `DM_VK_NDSR=gsr2` contra `fsr`, na varanda e em Kokiri.
     - Comparar a cintilação nas bordas ao girar, o ghosting no Link e nos NPCs, e o tempo de GPU do slot (EASU 0,66 ms; esperado uns 2 ms).
   - Ajustes, se precisar: `DM_VK_NDSR_TSR_YUP`, `DM_VK_NDSR_TSR_REV`, `DM_VK_GSR2_CLARITY`.
9. **Antes de qualquer geração de quadros:** medir o LSFG nas mesmas cenas, como base.

**Versão 0.2.0-beta:** decidir se os itens de hoje entram nela ou ficam para a 0.2.1. As notas de versão (`output/build/release-notes-0.2.0-beta.md`) ainda não citam o Pokopia nem as mudanças de hoje. Depois do commit:
- `powershell -NoProfile -ExecutionPolicy Bypass -File output/build/build-signed.ps1 -Version 0.2.0-beta -Code 25`;
- teste no celular;
- publicação (`commit-tree` sobre `swap2/main`).

## Riscos em aberto

- **O DLSS mudou de padrão (bilinear → GSR2)** para o Star Fox e o FE sem teste no aparelho. Se der problema, `DM_VK_DLSS=1` volta ao bilinear.
- **Prova de remapeamento:** um falso negativo no Qualcomm custaria os mapas posicionados.
- **Cópia de profundidade desenhada:** nunca rodou numa GPU.
- **Passo B do NDSR:**
  - o layout da câmera não está conferido;
  - o bloco pode ser religado antes do dispatch;
  - pode haver ghosting em personagens;
  - o histórico depende de `vka_frame()` avançar uma vez por dispatch do NDSR.
- **Pack do mesh:**
  - pode empatar de novo;
  - o caminho de atomic adds não foi testado em subgroups de 64;
  - o primeiro uso compila uns 48 pipelines em segundo plano.
- **O estado do substituto do DLSS não tem trava** entre threads de gravação (o upstream é igual).

## Resultados no celular (20/11, manhã)

POCO F7 Ultra, app de teste com o APK da noite (`adb install -r`), cópia do save da varanda (`s2bench/0400486024DEC000-user`). Sessões registradas em `POCO-FILA.md`.

### Zelda: mesh na varanda (Qualcomm 891.14, `output/bench/20261120-0650-n20-mesh`)

| Variante | GPU p50 (ms) | fps | Observação |
|---|---|---|---|
| base (run 2) | 38,93 | 21,2 | o run 1 não vale: compilou os pipelines depois da troca de driver |
| `DM_VK_MESH_PACK=1` | 39,61 / 39,73 | 17,9 / 14,5 | 112,5 de 116,5 dispatches empacotados por quadro; **sem ganho**; mais engasgos (p99 128-324 ms: pipelines empacotados compilando em segundo plano, celular a 95 °C) |
| `FUSE_TASK=1, MESH_CPU=1` | 38,84 / 38,73 | 21,5 / 18,5 | dispatches do controlador por quadro de 157 para 110; GPU dentro do ruído (−0,1 a −0,2 ms) |
| pack + fuse | 50,30 / 39,73 | 16,8 / 10,9 | o run 1 caiu numa cena diferente (2.962 draws); sem ganho |

- **Conclusão:** pôr dois grupos por wave **não reduz o tempo de GPU** no 891.14. O compute do mesh não está limitado por lanes ociosas, e sim por outra coisa (memória ou latência dos raw loads, as barreiras entre lotes; ver o lookahead no ANALISE-MESH). Os switches ficam desligados. O PACK não deve virar padrão.
- **Pack check** (`DM_VK_MESH_PACK=2 DM_VK_MESH_PACK_CHECK=4`, Turnip V39, `output/bench/20261120-0645-n20-diag`):
  - os módulos mesh conferidos batem palavra por palavra;
  - **dois módulos task diferem** (`a5288d0a6c4971fd`: 45-234 de 128-256 palavras; `efaa4fa6a80ba719`: 319-396 de 1.024). O sentinela e as entradas são os mesmos nas duas execuções, e a primeira palavra diferente muda de um dispatch para outro. **Bug provável no empacotamento de task**, aberto.
- **Tempo por draw** (`DM_VK_GPUPROF_DRAWS=1`): funciona (1.373 draws em 143 passes), mas atribuía **0,00 ms** de compute do mesh aos draws. A causa é que o draw do fallback é o estágio de vértice que puxa os vértices: a chave do mesh fica no slot do vértice, e os slots de mesh e task ficam vazios. **Corrigido** em `vka_gprof.c` (procura o compute anterior em todo draw e compara também com a chave do vértice); APK `output/noite-2026-11-20/swap2-native-test-noite-2026-11-20b.apk`.
- O draw mais caro da varanda não é mesh: `vs b1f06157308e3b22 fs 560bba8ac990993d`, 8,3 ms, mais 6,1 ms do mesmo vs com `fs 5684f5e658eda176`, no passe 89 de 976x549.

### Portes conferidos no log (Zelda, Turnip V39)

- `guest placed memory: passed guest-buffer map/remap`: a prova de remapeamento passou e não houve falso negativo.
- `custom GPU driver Turnip_Gen8_V39: … is mapped in the process`.
- `GPU time: the timestamp tick measured against the host clock is 52.08 ns, as the driver's 52.08 ns`.
- `DM_VK_MEMREPORT`: até 2,7 GB vivos em 3.426 objetos, 0 alocações falhas.
- Nenhuma linha `sampler reduction … not applied`.

### Zelda: câmera para o NDSR (`DM_VK_NDSR_CAM_LOG=10`)

- **Bloco:** achado no estágio 0, slot 9 (0x3500 bytes). Projeção perspectiva com cot(fov/2) = 2,414 (fov de 45°) e aspecto 1,778. **Sem jitter** (P[0][2] = P[1][2] = 0). **Profundidade não invertida** (near = −w, estilo GL), ao contrário do que o código supunha; ele detecta isso.
- **Profundidade:** D32F de 976x549, achada pelo gancho `OP_SET_RT` (1 candidata).
- **Câmera fixa em (0; 1,5; 3) nos 10 quadros**, que caíram antes do jogo (quadro 1510). Falta repetir ao vivo durante o jogo.

### Zelda: SGSR2 no slot do NDSR (891.14, `output/bench/20261120-0727-n20-ndsr`)

- **Câmera durante o jogo (varanda):**
  - posição (−38; 121; 14);
  - linhas da view ortonormais (comprimento 1,000; produto interno ≈ 0);
  - projeção perspectiva com cot(fov/2) = 2,1445 (fov de 50°) e aspecto 1,778;
  - sem jitter;
  - profundidade GL não invertida.

  **O layout do bloco (linhas 0-2 e 7-10) está confirmado neste build.**
- **Caminho temporal:** roda o tempo todo, sem recair no FSR 1, exceto um quadro com dois dispatches do NDSR. O histórico zera em "camera cut" uma vez no começo.
  - **Custo:** GPU p50 41,84 / 40,87 ms contra 38,78 / 39,07 ms do EASU, ou seja, **+2,4 ms** (o estimado era ~2 ms).
- **Imagem: QUEBRADA no APK da noite** (ruído colorido na tela inteira).
  - **Causa:** a entrada RGB9E5 da rede é uma textura sobre a memória do alvo R11G11B10F da cena. O `tsr_run` criava a view no formato da imagem (122) e lia as palavras RGB9E5 como B10G11R11.
  - **Corrigido** em `vka_ndsr.c`: a entrada agora passa pela view da própria textura (`vka_tex_id_view`). APK `swap2-native-test-noite-2026-11-20c.apk`, a retestar.
- **Tempo por draw com a correção de atribuição:** 8,50 ms de compute do mesh atribuídos. Os mais caros:

  | Mesh | GPU (ms) | Observação |
  |---|---|---|
  | `fed302d791a4ba43` | 1,85 | 2 draws |
  | `eb021183bf9b0092` | 1,59 | o espantalho |
  | `3439aaa071d868ae` | 0,64 | 4 draws |
  | `e6df2f14035e7be7` | 0,58 | 4 draws |

  - No 891.14, os intervalos dentro dos passes se juntam (0,64 ms para 1.285 draws); no Turnip eram 42 ms. Ali só o compute se separa por draw.
- **Reteste com a correção** (APK `…-20c`, `output/bench/20261120-0755-n20-gsr2fix`): **imagem correta** (`output/bench/n20-shots/crop-gsr2fix.png`). Ela é um pouco mais suave que o EASU, e o Navi deixa um rastro curto (ghosting esperado sem máscara de personagens).
  - O histórico zera ("first frame") depois de cada quadro com dois dispatches do NDSR: pequeno, aberto.
  - O fps desse run não vale: celular a 83 °C.

### Star Fox: substituto do DLSS (891.14, `output/bench/20261120-0759-n20-starfox`)

- **Passou.** No log, nesta ordem:
  - `DLSS network resized to 768x432 (from 1920x1080)`;
  - `colour NVN format 0x38 (VkFormat 37, sRGB: read decoded), output … 0x29 (VkFormat 97, linear)`;
  - GSR2 3-pass com profundidade D32 e movimento RG16F (`mv scale -384 216`), e o jitter do jogo seguido.
- **Brilho correto** na cena do Pigma (`output/bench/n20-shots/starfox-gsr2-s.jpg`): escura e cinematográfica, sem os meios-tons estourados de 18/11.
- **Desempenho:** 44 fps e GPU p50 7,5 ms.
- A comparação com `DM_VK_DLSS=1` não rodou: o jogo não iniciou no segundo lançamento.
- **Fire Emblem:** não testado. O jogo não está mais no celular (o usuário pediu para apagá-lo em 18/11).

### Yoshi e Hyrule Warriors: bibliotecas 45ce

- **Yoshi:** carrega `v-45cedbd878f7` (97.106 shaders, 2.034 MB) e chega ao título a 56 fps, GPU 4,3 ms. Os `[RED] … is not in the shader library` esperados são os 36.048 que não compilam.
- **Hyrule Warriors:** carrega `v-45cedbd878f7` (101.844 shaders, 3.352 MB). Tela de configuração do primeiro início a 60 fps, só 18 linhas `[RED]`. O pacote de teste já estava no celular desde 18/11, então nada foi enviado.

### Não testado no celular

- **Pokopia:** o pacote de teste dele foi apagado em 17/11, e precisa de ~10 GB de pacote mais a biblioteca de 6 GB. O celular tem **7,1 GB livres**.
  - Para testar, é preciso liberar espaço. Candidatas: as bibliotecas antigas no `Work/0400486024DEC000/test-pack/shaders` (6 versões antigas) e a `v-e3d2789e93f6` do Hyrule (5,3 GB). Isso é decisão do usuário.
- Mali, Xclipse e o ShuffleXor do V@07xx: não há esses aparelhos aqui.
- Hyrule Field com o mesh e o caminho de atomic adds do pack: ficaram de fora, porque o pack não deu ganho.

### Arquivos mudados nesta manhã

- `dm/gfx/vk_android/vka_gprof.c`: a atribuição do compute do mesh ao seu draw.
- `dm/gfx/vk_android/vka_ndsr.c`: a entrada do caminho temporal pela view da própria textura.
- Os APKs `…-20b.apk` e `…-20c.apk` (o mais novo, com as duas correções) estão em `output/noite-2026-11-20/`.

### Resumo da manhã

| Teste | Resultado |
|---|---|
| Portes (remap probe, driver mapeado, tick medido, memreport) | passou |
| Tempo por draw | passou depois da correção (era 0 ms de mesh) |
| Pack do mesh | **sem ganho** de GPU; dois módulos task diferem no check |
| FUSE_TASK / MESH_CPU | dentro do ruído |
| Câmera do NDSR | layout confirmado |
| SGSR2 no NDSR | **imagem quebrada → corrigida**; +2,4 ms de GPU |
| Star Fox DLSS | passou, brilho correto |
| Yoshi, Hyrule (bibliotecas 45ce) | iniciam |
| Pokopia | sem espaço no celular |
| Fire Emblem | jogo ausente |

### Pokopia (20/11, 08:14-08:30, com o OK do usuário para liberar espaço)

- **Espaço no celular:**
  - apagadas as bibliotecas antigas de teste: 6 versões do Zelda em `Work/0400486024DEC000/test-pack/shaders` e a `v-e3d2789e93f6` do Hyrule (11,7 GB); ficaram as `v-45cedbd878f7`;
  - livres: de 7,1 GB para 20 GB, e 14 GB depois do pack.
- **Pack de teste:** montado no PC a partir de `D:\Torrents\PPP ROM\0400A3A01EE4C000-work\dumpfix`.
  - Essa pasta tem o exefs do base e do update copiados do celular. No PC, além do `main`, também `sdk` e `subsdk0` estão truncados: 7.327.310 contra 7.327.611 bytes.
  - O romfs é uma junção para a pasta `PPP ROM`. Para apagar a pasta, usar `cmd /c rmdir` na junção.
  - O pack ficou em `…-work\android-pack` (5,8 GB) e foi enviado para `Work/0400A3A01EE4C000/test-pack`.
- **Partida** (Turnip V39, cópia do save do usuário, `output/bench/20261120-0826-n20-pokopia`):
  - biblioteca `v-45cedbd878f7` carregada (131.410 shaders, 6.033 MB);
  - **59,8 fps, GPU p50 12,7 ms**, andando no mundo (`output/bench/n20-shots/pkp-ctl-shot-16669-s.jpg`);
  - nenhuma compilação travada e só 25 linhas `[RED]`.
  - O save já está depois da Poké Ball, então a parada original, num save novo, **não foi reproduzida** como tal. Falta conferir num save novo.
