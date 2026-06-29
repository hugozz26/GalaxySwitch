# Design do Driver de Leitura UFS (Snapdragon 865 - SM8250)

Este documento descreve as especificações técnicas, mapeamento de memória e estrutura de comandos para o desenvolvimento do driver de armazenamento físico de blocos UFS (Universal Flash Storage) que será integrado ao serviço de arquivos (`fs.kip`) em EL0.

---

## 📍 Mapeamento do Controlador UFS

O controlador host UFS no Snapdragon 865 segue o padrão de hardware **UFSHCI** (UFS Host Controller Interface) com algumas modificações proprietárias da Qualcomm.

* **Endereço Base MMIO (`UFSHCI_BASE`)**: `0x01D84000`
* **Tamanho do Espaço de Registradores**: `0x3000` bytes (12 KB)

### Principais Registradores do Controlador Host (UFSHCI)

| Offset | Nome | Descrição |
| :--- | :--- | :--- |
| `0x04` | `HCS` | Host Controller Status (Indica se o host está pronto) |
| `0x30` | `IS` | Interrupt Status (Sinaliza conclusão de transferências) |
| `0x34` | `IE` | Interrupt Enable |
| `0x50` | `UTRLBA` | UFS Transfer Request List Base Address (32 bits inferiores) |
| `0x54` | `UTRLBAU` | UFS Transfer Request List Base Address (32 bits superiores) |
| `0x58` | `UTRLDBR` | UFS Transfer Request List Doorbell (Registrador de acionamento) |
| `0x5C` | `UTRLCLR` | UFS Transfer Request List Clear |
| `0x60` | `UTRLRSR` | UFS Transfer Request List Run-Stop Register (Iniciar/Parar lista) |

---

## 🗂️ Estrutura de Transferência de Dados (DMA)

Como o UFS opera via DMA (Direct Memory Access), precisamos alocar e configurar estruturas na memória RAM para enviar comandos SCSI de leitura:

```
[Transfer Request Descriptor] (UTRD)
      |
      +---> [UPIU de Comando] (Command UPIU) -> Contém SCSI READ(10)
      |
      +---> [UPIU de Resposta] (Response UPIU) -> Recebe status do UFS
      |
      +---> [Tabela PRDT] (Physical Region Description Table)
                  |
                  +---> Aponta para os buffers na RAM onde os dados lidos serão gravados.
```

### 1. UFS Transfer Request Descriptor (UTRD)
Cada descritor de comando na fila tem 32 bytes e segue a estrutura:
* **DWORD 0**: Flags (Tipo de comando, direção da transferência).
* **DWORD 1**: Reservado.
* **DWORD 2**: Código de status da transação.
* **DWORD 3**: Reservado.
* **DWORD 4-5**: Endereço físico de 64 bits do **Command UPIU**.
* **DWORD 6-7**: Endereço físico de 64 bits do **Response UPIU**.

### 2. Comando SCSI READ(10)
Para ler blocos (setores) do UFS, enviamos o comando SCSI padrão `READ(10)` (`0x28`) empacotado no Command UPIU:
* **Byte 0**: Command Code = `0x28`
* **Byte 1**: Flags de cache/re-leitura.
* **Bytes 2-5**: LBA inicial (Logical Block Address - Endereço do setor de 32 bits).
* **Byte 6**: Reservado (Grupo).
* **Bytes 7-8**: Número de blocos a serem lidos (16 bits).
* **Byte 9**: Controle de comando.

---

## 💾 Integração com FatFs & Partições

1. **Leitura de Tabela de Partições (GPT)**:
   - O driver lerá o LBA 1 (Logical Block Address 1) para analisar a tabela de partições GPT do celular e identificar a partição onde o Horizon OS está localizado.
2. **Biblioteca FatFs**:
   - Integraremos a biblioteca FatFs (`ff.c`) ao código do `fs.kip`.
   - Mapearemos as funções da API FatFs (`disk_initialize`, `disk_read`) diretamente para as funções do nosso driver UFS:

```cpp
DRESULT disk_read(
    BYTE pdrv,     /* Unidade Física */
    BYTE* buff,    /* Buffer de destino na RAM */
    LBA_t sector,  /* Setor inicial (LBA) */
    UINT count     /* Número de setores */
) {
    if (pdrv == 0) {
        return ufs_read_blocks(buff, sector, count) == 0 ? RES_OK : RES_ERROR;
    }
    return RES_PARERR;
}
```

---

## 🛠️ Plano de Implementação (Amanhã)

1. **Mapeamento no Kernel**:
   - Adicionar a faixa de memória do UFS (`0x01D84000`, `0x3000`) ao mapeamento do kernel para permitir acesso a esses registradores físicos.
2. **Criação do KIP `fs.kip` Customizado**:
   - Criar uma versão reduzida do `ams::fs` que inicializa o controlador UFS (caso já não esteja ativo) e monta a partição do Horizon.
