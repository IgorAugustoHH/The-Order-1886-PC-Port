# Pesquisa: correções de AMD/Intel em outros ports (15/11/2026)

Projetos consultados (remotos `spartan` e `julio` no bbport-base; clone em `pesquisa-ports/mateus`):

| Projeto | O que é | Hardware de teste |
|---|---|---|
| FelipePrado0/SpartanPort | port do God of War III, base Supermedo | RX 6600 (Windows), Intel Arc |
| JulioCacko/The-Order-1886_pc | fork do SpartanPort adaptado ao The Order | herda o SpartanPort |
| mateussmeneses/theorder1886-port | port do The Order que credita correções do TOport | RX 9070 XT com RADV (Bazzite) |

Nenhum deles é base nova (decisão de 15/11): só consulta.

## 1. HTILE draw-expand (mateussmeneses) — NÃO temos
- **Sintoma na AMD/RDNA4:** sem ele, o gameplay fica com luz chapada, sem sombras dinâmicas
  (carroça, caixas, sacos de areia, NPCs); cutscenes ficam certas. A correção da luz do sol
  (readback) sozinha não basta na RDNA4.
- **Causa:** a conversão EVSM (compute `0x8ea0ef5b`) lê o depth pelo caminho de shader e recebe o
  estado "limpo" do HTILE, porque nada escreve o HTILE enquanto o depth é desenhado.
- **Correção:** em `BeginRendering`, quando um passe escreve depth, preencher o Zmask do HTILE com
  `0xf` (descomprimido) no tamanho `HtileUncompressedSize` (um u32 por tile 8x8, grade alinhada a 64,
  vezes as camadas). Uma vez por endereço, e de novo após clear. Mais um complemento em
  `buffer_cache.cpp` (`HtileReadValue`: um shader que lê HTILE vê o valor que o hardware teria escrito).
- **Arquivos deles:** `renderer_vulkan/vk_rasterizer.cpp` (~3760), `renderer_vulkan/htile_expand.h`,
  `buffer_cache/buffer_cache.cpp` (~770), `vk_rasterizer.h` (`uncompressed_htiles`).
- **Liga com:** issues #26, #29, #31 (sombras/luz) e suspeita do zoom da mira borrado no Mint
  (a profundidade de campo lê depth).

## 2. Vértices/constantes de 16 bits (mateussmeneses, de TdlifePeng `7d8d5af`) — NÃO temos
- **Sintoma:** objetos tremendo na AMD RDNA (capítulos 2 e 3).
- **Causa:** compute shaders do jogo usam const buffers com `element_size == 2` e base só 2-byte
  alinhada. Na AMD `needs_buffer_offsets` é falso, então o offset de word (B16) não era emitido.
- **Correção:** `spirv_emit_context.cpp`: `needs_u16 = GetElementSize() == 2` força o offset B16 e o
  alias U16 do buffer mesmo sem `needs_buffer_offsets`.
- **Liga com:** #26, #29, #31, #52 (piscadas e objetos instáveis em AMD).

## 3. MSAA de 1 amostra (SpartanPort `10a7864b`, `55eaa5d8`) — NÃO temos
- **Sintoma:** linhas pretas com pontas na luz, névoa e bloom.
- **Causa:** leitura por shader (`texelFetch` em `sampler2DMS`) de um depth D32S8 de 2 amostras
  devolve 0 na metade de baixo dos tiles 8x8 comprimidos.
- **Só nos drivers proprietários do Windows:** AMD (RX 6600) e Intel (Arc A750, B580, 140V).
  **RADV lê certo** — não vai reproduzir no Mint.
- **Correção:** criar as imagens multisample do jogo com 1 amostra, mantendo tamanhos/endereços do
  guest (`guest_samples`); padrão ligado só em `VK_DRIVER_ID_AMD_PROPRIETARY` e
  `VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS` (`spartanport_msaa_default.h`).
- **Liga com:** #36 (riscas pretas), #48 (Intel Arc B580 com barras). Precisa confirmar se o The Order
  lê depth de 2 amostras (captura de quadro).

## Outras notas
- mateussmeneses: barreira SSBO store→load só ligada na NVIDIA (`needs_ssbo_store_load_barrier`);
  na AMD wave32 nunca validaram.
- `pesquisa-ports/mateus/docs/ISSUE_EVIDENCE_2026-11.md`: logs de RX 9070, 6500 XT, 580, Vega, 890M.

## Ordem sugerida no Mint (R9700, RADV)
1. HTILE draw-expand → testar sombras do gameplay e o zoom da mira.
2. 16 bits → objetos tremendo/piscando.
3. MSAA → só testável no Windows com AMD/Intel (pedir teste a usuários); no Mint, forçar com variável.
