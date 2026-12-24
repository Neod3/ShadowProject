# Validação local da biblioteca `core` (fora do jogo)

A biblioteca `src/core/` (Obb, RaySlab, Attenuation, Alpha) foi compilada e
testada **fora do ambiente MSVC/Windows**, usando g++ 13 (Ubuntu), com
DirectXMath (cabeçalhos oficiais da Microsoft, que são portáveis) e Catch2
amalgamado, apenas para confirmar que a matemática está correta antes da
integração com o jogo.

**Resultado:** 15 casos de teste, 22 asserções, todas aprovadas. Inclui:

- Interseção raio–OBB (slab test) com casos de acerto e erro.
- Cenário A do plano (mesa bloqueando vela sobre o chão).
- Atenuação vanilla (`1 - (d/r)²`) e InverseSquare.
- Fórmula de α revisada (seção 6.4 do plano), incluindo o Cenário B
  (segunda vela preservando parte da iluminação).
- Composição de visibilidade de vários oclusores.

**O que isso NÃO valida:** nada que dependa do motor (CommonLib, D3D11,
estruturas do Skyrim). Isso só acontece na Fase 1, no jogo real, nos
experimentos E1–E7 do plano de desenvolvimento.

**Reprodução** (requer git e g++; feito num container Linux de propósito
geral, não no ambiente de build do projeto):

```bash
git clone --depth 1 https://github.com/microsoft/DirectXMath.git
git clone --depth 1 --branch v3.7.1 https://github.com/catchorg/Catch2.git

# shim mínimo de sal.h (anotações SAL são no-ops fora do MSVC)
mkdir -p shim && cat > shim/sal.h << 'SAL'
#pragma once
#define _In_
#define _In_reads_(x)
#define _In_reads_bytes_(x)
#define _Out_
#define _Out_opt_
#define _Out_writes_(x)
#define _Out_writes_bytes_(x)
#define _Success_(x)
#define _Use_decl_annotations_
#define _Analysis_assume_(x)
SAL

g++ -std=c++23 -O1 -Wall -Wextra \
  -Isrc -IDirectXMath/Inc -Ishim -ICatch2/extras \
  src/core/*.cpp tests/core/*.cpp Catch2/extras/catch_amalgamated.cpp \
  -o sp_tests
./sp_tests
```

No projeto real (MSVC + Windows SDK via vcpkg), o `sal.h` verdadeiro é usado
e este shim não é necessário.
