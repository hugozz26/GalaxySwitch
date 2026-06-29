# Relatório Técnico de Desenvolvimento: Porte do Horizon OS para Samsung Galaxy S20 FE 5G (SM8250)

**Data de Registro:** 29 de Junho de 2026  
**Dispositivo Alvo:** Samsung Galaxy S20 FE 5G (Qualcomm Snapdragon 865 - SM8250)  
**Arquitetura:** ARMv8.2-A (AArch64 - Cores Cortex-A77/A55)  
**Status do Projeto:** Fase 2.5 (Kernel) Concluída e Verificada. Fase 3 (Serviços) Compilada e Pronta para Teste.

---

## 📋 Sumário
1. [Fase 1: Hello World Bare-Metal (Concluído)](#fase-1-hello-world-bare-metal)
2. [Fase 2 & 2.5: Porte do Kernel Mesosphere (Concluído & Verificado)](#fase-2--25-porte-do-kernel-mesosphere)
3. [Fase 3: Serviços Stratosphère em EL0 (Compilados & Integrados)](#fase-3-serviços-stratosphère-em-el0)
4. [Tabela de Erros Solucionados](#tabela-de-erros-solucionados)
5. [Guia de Recuperação e Restauração (Android Stock)](#guia-de-recuperação-e-restauração)
6. [Próximos Passos (Planejamento)](#próximos-passos)

---

## 🚀 Fase 1: Hello World Bare-Metal
**Objetivo:** Provar o controle da CPU em baixo nível e obter acesso à tela do celular sem nenhum sistema operacional rodando.

### Detalhes de Implementação
- **start.S**: Inicialização em EL1 (Exception Level 1), desligando MMU e Caches de dados/instruções.
- **framebuffer.c**: Renderizador de texto simplificado em 1080x2400 (32bpp) com matriz de fonte `font8x8`.
- **Endereço do Framebuffer (Continuous Splash)**: Identificado fisicamente em `0x9C000000` (mapeamento contínuo herdado do bootloader ABL da Samsung).
- **Makefile & repack_boot.py**: Script utilitário para extrair a Device Tree (DTB) e Ramdisk originais do backup do S20 FE, mesclando nosso payload customizado.

### Acertos & Resultados
- O celular executou o binário de teste com sucesso.
- A tela exibiu as tabelas de mapeamento de registradores e informações do processador.
- **Verificação de PSCI**: O reset do aparelho via chamada SMC PSCI (`0x84000009` / `PSCI_SYSTEM_RESET`) funcionou perfeitamente.

---

## 🛠️ Fase 2 & 2.5: Porte do Kernel Mesosphere
**Objetivo:** Adaptar o microkernel Mesosphere (o kernel real do Nintendo Switch) para rodar nativamente na arquitetura do Snapdragon 865.

### Detalhes de Implementação
* **GICv3 (Interrupt Controller)**: Substituição completa do driver GICv2 do Tegra X1 pelo GICv3 nativo do SM8250. Implementamos a inicialização dos distribuidores (`GICD` em `0x17A00000`) e redistribuidores (`GICR` em `0x17A60000`) usando registradores de sistema ARM64 (`ICC_PMR_EL1`, `ICC_IGRPEN1_EL1`).
* **Multicore & PSCI**: Implementação da inicialização de núcleos adicionais (Core 1, 2 e 3) via chamadas SMC padrão PSCI (`0xC4000003`).
* **Toolchain de Compilação**: Adição do CPU Cortex-A77 e regras específicas de otimização no make system do Atmosphère (`common.mk`).

```mermaid
graph TD
    ABL["ABL (Samsung)"] -->|"Lê Image"| K_START["start.s (Kernel Entry)"]
    K_START -->|"Desenha Listras Físicas"| FB["Framebuffer (0x9C000000)"]
    K_START -->|"Invoca Loader"| KLD["kernel_ldr (EL1)"]
    KLD -->|"Configura Page Tables & KASLR"| KM["kern_main.cpp (Mesosphere)"]
    KM -->|"Carrega Pacote INI1"| EL0["Espaço de Usuário (EL0)"]
```

---

## 📦 Fase 3: Serviços Stratosphère em EL0
**Objetivo:** Compilar os serviços originais do Switch OS que rodam em espaço de usuário (EL0) para gerenciar o ecossistema do sistema de arquivos e processos.

### Detalhes de Implementação
* **Instalação de Dependências**: Detecção e instalação via `dkp-pacman` da biblioteca `switch-libjpeg-turbo` para compilação da `libstratosphere`.
* **Módulos Compilados (Formato `.kip` - AArch64 EL0)**:
  - `loader.kip` (~190 KB): Gerencia o carregamento de processos e executáveis.
  - `sm.kip` (~31 KB): Service Manager (Gerenciador de IPCs do sistema).
  - `pm.kip` (~49 KB): Process Manager (Gerencia ciclo de vida e permissões).
* **Empacotamento Monolítico**: Executado `build_mesosphere.py` integrando `kernel.bin` + `kernel_ldr.bin` + os 3 KIPs compilados em um bloco estruturado **`INI1`** real.
* **Resultado Atual**: Imagem de boot de **3.45 MB** (`horizon-mesosphere-boot.img`) pronta para teste no hardware.

---

## ❌ Tabela de Erros Solucionados

| Fase | Erro/Problema | Causa Raiz | Solução |
| :--- | :--- | :--- | :--- |
| **2** | Compiler Warning `-Werror=array-bounds` | Loop de inicialização do GICv3 extrapolava o array interno de prioridades `ipriorityr`. | Expandimos a tabela `ipriorityr` para 255 words (1020 bytes/interrupts) e ajustamos a área de padding no arquivo de cabeçalho do board. |
| **2** | Assembler Error: `ERET_WITH_SPECULATION_BARRIER` | Macro ausente devido a arquivo de inclusão faltando no cabeçalho de montagem de `start.s`. | Adicionamos `#include <mesosphere/kern_select_assembly_macros.h>` no topo do `start.s`. |
| **2.5** | **Crash Inicial (Tela Preta → Reset)** | Flasheávamos apenas o kernel cru. Faltava a inicialização das tabelas de página do `kernel_ldr` e o cabeçalho `INI1` de processos. | Utilizamos o script `build_mesosphere.py` para gerar o pacote monolítico com os offsets corretos de metadados e stub INI1. |
| **2.5** | **Tela Preta Infinita (Sem reset)** | Tentamos desenhar o framebuffer via virtual memory linear-mapped no kernel. Como o framebuffer (`0x9C000000`) não está mapeado no TTBR1 e as caches estavam ativas, gerou um **Data Abort em EL1** (Page Fault). | Movemos a rotina de desenho das listras de depuração para o **Assembly de inicialização (`start.s`)**, escrevendo fisicamente em `0x9C000000` antes de habilitar a MMU e caches. |
| **3** | `jpeglib.h: No such file or directory` | Toolchain do devkitPro no WSL não continha a biblioteca portabilidade de compressão JPEG. | Instalamos o pacote `switch-libjpeg-turbo` usando o gerenciador de pacotes `dkp-pacman`. |
| **3** | Falha de Compilação no BPMP (`fusee/boot`) | O Makefile tentava compilar o bootloader BPMP (ARM 32 bits do Switch), que requer a toolchain `devkitARM` inexistente. | Isolamos os alvos e compilamos os KIPs AArch64 desejados diretamente das suas subpastas. |

---

## 📲 Guia de Recuperação e Restauração

Sempre que terminar uma rodada de testes no hardware real, execute estes passos para voltar para o Android oficial:

1. Desligue o celular segurando **Power + Volume Down** por 10 segundos.
2. Com o USB conectado, segure imediatamente **Volume Up** ao reiniciar para entrar no TWRP Recovery.
3. No TWRP, vai em **Reboot** -> **Fastboot** (o celular entrará no modo azul **FASTBOOTD**).
4. No PowerShell do computador, execute:
   ```powershell
   cd "d:\nintendo S20\horizon-port"
   fastboot flash boot backups\boot_stock.img
   fastboot reboot
   ```
5. O Android iniciará normalmente, mantendo todos os seus dados e aplicativos intactos.

---

## 🔮 Próximos Passos (Amanhã)

1. **Testar Boot com KIPs**:
   - Gravar a imagem atualizada contendo os processos reais `loader`, `sm` e `pm` e validar se o sistema inicia até o loop de idle com sucesso (barra de depuração visível e sem reinicializações).
2. **Portar o Filesystem (`fs.kip`)**:
   - Iniciar o mapeamento e desenvolvimento do driver de armazenamento físico do S20 FE (UFS/eMMC) para que o serviço `fs` consiga carregar partições e carregar mais módulos em EL0.
