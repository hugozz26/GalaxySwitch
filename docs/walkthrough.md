# Walkthrough: Horizon OS Port (SM8250) - Fase 1, Fase 2 & Fase 3 Iniciais Concluídos!

Concluímos com sucesso a Fase 1, Fase 2, Fase 2.5 (Correção do Bootloader) e a Fase 3 Inicial (Compilação e integração de KIPs de espaço de usuário em EL0).

---

## 🚀 Fase 1: Hello World Bare-Metal (Verificado)
* Executamos código cru na CPU em EL1 e desenhamos na tela do aparelho em 1080x2400 (32bpp) sem MMU/Caches.

---

## 🛠️ Fase 2 & 2.5: Adaptação do Kernel Mesosphere (Verificado)
* Portamos o kernel Mesosphere (Nintendo Switch) para o Snapdragon 865.
* Criamos o suporte a GICv3 e PSCI para controle multicore.
* Ajustamos a cadeia de bootloader `kernel_ldr` para Cortex-A77.
* **Resultado**: O celular carregou o kernel e exibiu as listras coloridas (Verde, Azul, Vermelho) no topo do display em EL1, confirmando a correta inicialização do Mesosphere!

---

## 📦 Fase 3: Serviços Stratosphère em Espaço de Usuário (EL0)

Demos o primeiro passo importante para subir o ecossistema do Switch OS em espaço de usuário (EL0), compilando os KIPs cruciais do **Stratosphère**.

### 1. O Que Foi Feito
* **Resolução de Dependências do DevKitPro**:
  - Instalamos o pacote `switch-libjpeg-turbo` portado na toolchain para permitir a compilação completa da biblioteca `libstratosphere`.
* **Compilação de Módulos Independentes de Hardware**:
  - Compilamos com sucesso em formato `.kip` (AArch64 EL0) os serviços fundamentais do Stratosphère:
    - [loader.kip](file:///d:/nintendo%20S20/horizon-port/out/loader.kip) (190 KB): Gerencia o carregamento de processos e executáveis.
    - [sm.kip](file:///d:/nintendo%20S20/horizon-port/out/sm.kip) (31 KB): O Service Manager que gerencia o registro e despacho de portas de serviços.
    - [pm.kip](file:///d:/nintendo%20S20/horizon-port/out/pm.kip) (49 KB): O Process Manager que lida com o gerenciamento de ciclos de vida dos processos.
* **Empacotamento e Atualização do Boot.img**:
  - Executamos `build_mesosphere.py` passando os 3 KIPs reais como argumentos.
  - O script gerou um bloco **`INI1`** real contendo os 3 KIPs indexados.
  - Atualizamos a imagem final `horizon-mesosphere-boot.img` com o novo payload integrado de 3.45 MB.

### 2. Resultados Gerados (na pasta `out/`):
* [loader.kip](file:///d:/nintendo%20S20/horizon-port/out/loader.kip): Serviço Loader do Switch OS.
* [sm.kip](file:///d:/nintendo%20S20/horizon-port/out/sm.kip): Serviço Service Manager do Switch OS.
* [pm.kip](file:///d:/nintendo%20S20/horizon-port/out/pm.kip): Serviço Process Manager do Switch OS.
* [horizon-mesosphere-boot.img](file:///d:/nintendo%20S20/horizon-port/out/horizon-mesosphere-boot.img): Imagem final de boot contendo Kernel + Loader + KIPs integrados!

---

## 📲 Como Testar Flasheando o Kernel Mesosphere com KIPs

Para testar a inicialização com os processos de espaço de usuário integrados:

1. **Entrar no modo Fastbootd:**
   - Celular conectado no cabo USB.
   - Pressione e segure **Power + Volume Down** por 10 segundos.
   - Quando a tela apagar, segure **Volume Up** para entrar no TWRP.
   - No TWRP, clique em **Reboot** -> **Fastboot** (tela azul).

2. **Flashear a Imagem Corrigida:**
   - No PowerShell do Windows no computador, execute:
     ```powershell
     cd "d:\nintendo S20\horizon-port"
     fastboot flash boot out\horizon-mesosphere-boot.img
     fastboot reboot
     ```

3. **Restaurar o Android Normal:**
   - Para voltar para o Android a qualquer momento, retorne ao modo FASTBOOTD e execute:
     ```powershell
     fastboot flash boot backups\boot_stock.img
     fastboot reboot
     ```
