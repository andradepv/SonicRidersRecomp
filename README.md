# Sonic Riders Recomp (não oficial)

🇧🇷 Português · [🇺🇸 English](README.en.md)

Versão nativa para Windows do **Sonic Riders de PlayStation 2 (USA, SLUS-21331)**, feita por recompilação estática: o programa do disco é traduzido para C++ e compilado para o seu PC. Não é um emulador com o jogo dentro.

> **Este repositório não contém o jogo.** Não há ISO, BIOS, músicas, vídeos, imagens, modelos nem código do jogo aqui. Você precisa ter o seu próprio Sonic Riders e usar a ISO feita a partir do seu disco. Não pergunte onde baixar.

## Direitos

**Sonic Riders**, Sonic the Hedgehog, seus personagens, nomes, músicas, imagens e código pertencem à **SEGA** (© SEGA). PlayStation e PlayStation 2 são marcas da Sony Interactive Entertainment.

Este é um projeto de fãs, sem fins lucrativos, **sem ligação com a SEGA, a Sonic Team ou a Sony e sem aprovação delas**. As marcas são citadas só para dizer com qual jogo o projeto funciona. A licença deste repositório vale para o código escrito para o projeto e não dá nenhum direito sobre o jogo.

Se você representa a detentora dos direitos e tem alguma objeção, abra uma *issue*.

## Como criar o jogo

1. Baixe este repositório (**Code > Download ZIP**) e extraia em um caminho curto e sem acentos, por exemplo `C:\SonicRiders`.
2. Arraste a sua ISO para cima de **`SonicRidersBuilder.exe`**, ou abra o programa e escolha a ISO.
3. Se faltar algum programa de compilação, ele mostra a lista e pergunta se pode instalar.
4. Espere. A compilação leva cerca de 30 minutos em um computador de 6 núcleos.
5. Jogue por **`SonicRiders\Jogar.bat`**.

O Windows pode avisar que o `.exe` é de um editor desconhecido, porque ele não tem assinatura digital. O código dele está em [`builder/`](builder/builder.cpp); se preferir, [compile você mesmo](#compilar-o-builder).

### O que é preciso

| | |
|---|---|
| Sistema | Windows 10 ou 11 de 64 bits |
| Memória | 16 GB recomendados (com menos, a compilação fica bem mais lenta) |
| Disco | 12 GB livres, mais uns 7 GB se ainda não tiver o compilador da Microsoft |
| Placa de vídeo | Com Vulkan 1.3. Sem ela, o jogo desenha pelo processador, mais devagar |
| Internet | Só para criar o jogo: baixa as bibliotecas livres listadas em [THIRD_PARTY.md](THIRD_PARTY.md) |
| ISO | Sonic Riders **americano**, SLUS-21331. A versão europeia ainda não funciona |

Programas usados na compilação: Visual Studio Build Tools 2022 (C++), CMake, Ninja e Git.

### O que o `SonicRidersBuilder.exe` faz

1. Confere se a ISO é a versão certa.
2. Extrai o disco para `SonicRiders\game`.
3. Compila o [PS2Recomp](https://github.com/ran-j/PS2Recomp), que traduz o programa do disco para C++ (pasta `generated`).
4. Compila o resultado junto com o código deste projeto.

Tudo acontece no seu computador; a ISO não é enviada a lugar nenhum.

> **Não distribua o que for gerado.** As pastas `SonicRiders`, `generated` e `build`, incluindo o `SonicRidersRecomp.exe`, contêm código e arquivos da SEGA. O `.gitignore` já as deixa fora do Git.

## Estado atual

O projeto está **em andamento**. Dá para jogar, mas ainda há o que revisar.

**Funciona:**
- corrida livre, Contra o Relógio, Grand Prix, História, Tag, Sobrevivência e Batalha
- 60 quadros por segundo no computador de testes (Ryzen 5 5500), com som e vídeos
- 2 jogadores
- desenho pela placa de vídeo, em até 4 vezes a resolução original
- corridas em widescreen, sem esticar a imagem
- saves em arquivos comuns, com cópias de segurança
- controles de Xbox, PlayStation, Switch e genéricos, e teclado
- menu próprio dentro do jogo (**Esc**, F1 ou L3+R3): vídeo, controles e saves

**Ainda não:**
- 3 e 4 jogadores
- mais de 60 quadros por segundo
- versão europeia
- DLSS, FSR, HDR e ray tracing (planejados)

**Pouco ou nada testado:** pistas e personagens que precisam ser liberados, a História e o Grand Prix até o fim, controles físicos e vibração, outros computadores e outras placas de vídeo.

Encontrou um defeito? Abra uma *issue* dizendo a pista ou tela, o que você fazia e o que esperava ver. **Não anexe arquivos do jogo.**

## Se não der certo

O registro completo fica em `build\builder.log`. Rodar o `.exe` de novo continua de onde parou.

| Mensagem | O que fazer |
|---|---|
| A ISO não é a esperada | Precisa ser a americana, sem modificações |
| Mova a pasta para um caminho curto | Use algo como `C:\SonicRiders` |
| Falta de memória ao compilar (`C1060`, `C1002`) | Feche outros programas ou rode `SonicRidersBuilder.exe SuaISO.iso --jobs 1` |
| Falha ao baixar bibliotecas | Confira a internet e rode de novo |

Os seus saves e ajustes ficam em `%APPDATA%\SonicRidersRecomp`.

## Para quem quer contribuir

| Pasta | Conteúdo |
|---|---|
| `src/overrides` | correções específicas do jogo |
| `src/runtime_patches` | arquivos do PS2Recomp modificados para este jogo |
| `src/render/vulkan` | desenho pela placa de vídeo |
| `src/core`, `src/input`, `src/media`, `src/ui` | disco e ajustes, controles, formatos de som, menu |
| `config` | endereços de funções e posições no executável; nenhum código do jogo |
| `external/PS2Recomp` | PS2Recomp, sem alterações |
| `builder` | código do `SonicRidersBuilder.exe` |

Nunca edite nem envie `generated`: corrija em `src/overrides`. Veja também [docs/INPUT.md](docs/INPUT.md) e [docs/MEDIA_FORMATS.md](docs/MEDIA_FORMATS.md).

### Compilar o builder

No *x64 Native Tools Command Prompt for VS 2022*:

```bat
cmake -S builder -B build/builder -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/builder
copy build\builder\SonicRidersBuilder.exe .
```

## Licença e créditos

O código deste projeto usa a [GPL-3.0](LICENSE), a mesma do PS2Recomp, do qual ele depende. Obrigado a **ran-j** e aos colaboradores do [PS2Recomp](https://github.com/ran-j/PS2Recomp). As demais bibliotecas estão em [THIRD_PARTY.md](THIRD_PARTY.md).
