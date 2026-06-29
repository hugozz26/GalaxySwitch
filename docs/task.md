# Checklist de Tarefas: Porte do Horizon OS para S20 FE 5G

## Fase 1: Ambiente de Boot & Hello World Bare-Metal
- [x] Configurar ambiente de compilação (WSL/Ubuntu ou Windows MSYS2)
- [x] Compilar o Hello World Bare-Metal (`Image`)
- [x] Empacotar a imagem como `horizon-test.img` usando `mkboot.py` / `repack_boot.py`
- [x] Fazer backup seguro do `boot` original do S20 FE
- [x] Realizar flash do `horizon-test.img` via fastboot
- [x] Testar e verificar renderização visual no display do aparelho
- [x] Restaurar o boot original (Android de volta ao normal)

## Fase 2: Adaptação do Kernel Mesosphere (Horizon OS)
- [x] Clonar repositório original do Atmosphère
- [x] Criar nova estrutura de board `qualcomm/sm8250` na árvore do Mesosphere
- [x] Adaptar MMIO remapeando endereços Tegra X1 para Snapdragon 865
- [x] Substituir driver de interrupções (GICv2 -> GICv3 com redistribuidores)
- [x] Implementar o shim de emulação do Exosphère (SMC interceptor/PSCI boot)
- [x] Compilar o kernel modificado (`kernel.bin` e `kernel_ldr.bin`)
- [x] Empacotar o kernel com cabeçalho ARM64 e gerar o `horizon-mesosphere-boot.img` via `repack_boot.py`
- [x] Corrigir o boot do Mesosphere empacotando o bootloader `kernel_ldr` e o INI1 stub (Fase 2.5)
- [x] Testar e verificar a inicialização com as listras de depuração na tela (Fase 2.5 Concluída!)

## Fase 3: Serviços Stratosphère
- [x] Desativar verificações criptográficas de assinatura da Nintendo (KIPs)
- [x] Compilar e empacotar todos os KIPs centrais (`loader.kip`, `sm.kip`, `pm.kip`, `fs.kip`, `boot.kip`, `spl.kip`, `ncm.kip`)
- [x] Adaptar o PM (Process Manager) e FS (Filesystem) para UFS/eMMC do S20 FE
- [ ] Integrar com o kernel Mesosphere

## Fase 4: Drivers Gráficos e UI
- [ ] Implementar driver de display nativo (MDSS/DSI) ou renderizador framebuffer
- [ ] Desenvolver empacotamento flashable via TWRP (ZIP)
