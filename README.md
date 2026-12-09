# LBF-OS64-BITS_v4.6.5_Kernel_3.9_Runtime_7.8
SISTEMA OPERACIONAL  x86-64 BITS

# LBF-OS64 BITS — Sistema Operacional Construído do Zero

**Arquitetura x86-64 | Kernel C + Assembly | FAT32 | USB EHCI | Explorer | Runtime 7.7 | SDK**

\<p align="center">   \<strong>Tecnologia construída por dentro, com transparência, controle e liberdade para desenvolver.\</strong> \</p>

\<p align="center">   \<img src="[https://img.shields.io/badge/Architecture-x86__64-blue?style=for-the-badge](https://img.shields.io/badge/Architecture-x86__64-blue?style=for-the-badge)" />   \<img src="[https://img.shields.io/badge/Kernel-C%20%2B%20Assembly-orange?style=for-the-badge](https://img.shields.io/badge/Kernel-C%20%2B%20Assembly-orange?style=for-the-badge)" />   \<img src="[https://img.shields.io/badge/Filesystem-FAT32-green?style=for-the-badge](https://img.shields.io/badge/Filesystem-FAT32-green?style=for-the-badge)" />   \<img src="[https://img.shields.io/badge/USB-EHCI-blue?style=for-the-badge](https://img.shields.io/badge/USB-EHCI-blue?style=for-the-badge)" />   \<img src="[https://img.shields.io/badge/SDK-Runtime%207.7-red?style=for-the-badge](https://img.shields.io/badge/SDK-Runtime%207.7-red?style=for-the-badge)" />   \<img src="[https://img.shields.io/badge/Status-In%20Development-yellow?style=for-the-badge](https://img.shields.io/badge/Status-In%20Development-yellow?style=for-the-badge)" /> \</p>

---

## 📖 Sobre o projeto

O **LBF-OS64 BITS** é um sistema operacional desenvolvido do zero para a arquitetura x86-64, utilizando C e Assembly.

Possui kernel próprio, gerenciamento de memória, sistema de arquivos FAT32, suporte a dispositivos, infraestrutura USB EHCI, interface gráfica, aplicações nativas e ferramentas de diagnóstico.

O projeto tem como objetivo construir uma plataforma segura, confiável, eficiente e transparente, na qual desenvolvedores possam compreender e controlar a tecnologia utilizada.

Sua arquitetura foi organizada para favorecer:

- Modularidade e organização do código.
- Independência tecnológica.
- Facilidade de manutenção.
- Evolução contínua do sistema.
- Integração entre Kernel e aplicações.
- Desenvolvimento de softwares nativos.

Um dos principais diferenciais está no Runtime e no SDK, que disponibilizam componentes reutilizáveis para facilitar a criação de aplicações.

A proposta é permitir que desenvolvedores, inclusive com o auxílio de Inteligência Artificial, consigam criar novos softwares para o LBF-OS64 de maneira mais simples, rápida e organizada.

## 🚀 Principais novidades desta versão

Esta atualização representa uma evolução importante na infraestrutura do sistema, especialmente no suporte USB EHCI, na integração com o Explorer, na reformulação do SDK e nas ferramentas de diagnóstico.

| Componente          | Evolução                                                                       |
| ------------------- | ------------------------------------------------------------------------------ |
| 🖥️ Explorer        | Nova organização da área de trabalho e acesso às aplicações                    |
| 🔴 Runtime 7.8      | SDK atualizado e componentes reformulados                                      |
| 🔌 EHCI             | Evolução do suporte USB 2.0 integrado ao Terminal e ao Gerenciador de Arquivos |
| ⏱️ TimeLab v1.3     | Diagnóstico de temporização, jitter e precisão                                 |
| 🧠 MemInfo v2.0     | Monitoramento da memória física                                                |
| 🎮 Runtime de Jogos | Seis jogos nativos                                                             |
| 🔍 ScanDisk v3.5    | Auditoria de arquivos e estruturas do banco de dados                           |
| 🔌 UART Lab v2.1    | Comunicação serial e monitoramento UART                                        |
| 🗄️ Runtime_Banco   | Ferramentas nativas de gerenciamento de banco de dados                         |
| ⚙️ Kernel           | Correções nas syscalls, no driver FAT32 e evolução do suporte a dispositivos   |

---

## 🔌 EHCI — Suporte USB 2.0 integrado ao sistema

Uma das evoluções importantes do LBF-OS64 BITS é o desenvolvimento e aperfeiçoamento do suporte ao controlador **EHCI (Enhanced Host Controller Interface)**, utilizado em controladores USB 2.0.

O trabalho envolve a infraestrutura de suporte USB no Kernel e sua integração com as aplicações executadas em Ring 3.

O objetivo é permitir que os recursos disponibilizados pela infraestrutura USB do sistema sejam utilizados diretamente pelos programas nativos.

Essa integração representa uma evolução em diferentes camadas da arquitetura:

### 1. Kernel — Ring 0

O suporte EHCI faz parte da infraestrutura de baixo nível do sistema operacional.

É nessa camada que ficam os mecanismos responsáveis pela comunicação com o controlador USB e pela disponibilização dos recursos necessários às camadas superiores.

### 2. Aplicações — Ring 3

A infraestrutura USB também foi integrada às aplicações nativas, permitindo que os programas utilizem os recursos de armazenamento disponibilizados pelo sistema.

Duas aplicações receberam atenção especial nessa evolução:

**Terminal OS**

- Integração com os recursos USB disponibilizados pelo sistema.
- Melhorias no suporte EHCI.
- Utilização dos recursos de armazenamento USB no ambiente de Terminal.

**Gerenciador de Arquivos**

- Integração com o suporte USB no ambiente gráfico.
- Acesso aos recursos de armazenamento disponibilizados pela infraestrutura USB.
- Utilização dos dispositivos USB nas operações de gerenciamento de arquivos.

### 3. Integração entre as camadas

O desenvolvimento do suporte EHCI demonstra a importância da integração entre o Kernel e as aplicações.

Não basta implementar o suporte ao controlador no nível mais baixo do sistema: é necessário disponibilizar seus recursos às aplicações que precisam utilizá-los.

Essa evolução amplia a capacidade do LBF-OS64 BITS de trabalhar com dispositivos USB e fortalece a integração entre hardware, Kernel, sistema de arquivos e aplicações nativas.

---

## 🖥️ Novo Explorer

O Explorer é a interface central do LBF-OS64 BITS. É através dele que o usuário acessa os aplicativos, ferramentas administrativas e jogos.

A nova organização amplia a integração entre as aplicações e facilita a utilização dos recursos do sistema.

### Aplicativos e ferramentas disponíveis

- Gerenciador de Arquivos.
- Terminal OS.
- Gerenciador de Tarefas.
- Gerenciador de Dispositivos PCI.
- Monitor de Memória — MemInfo.
- ScanDisk — Verificação de Disco.
- Monitor Serial UART.
- Diagnóstico de Timer — TimeLab.
- Jogos nativos.

O Explorer também permite administrar as janelas abertas, executar aplicações e organizar a utilização dos recursos disponíveis.

A proposta é manter uma interface simples, organizada e integrada aos recursos nativos do sistema operacional.

## 🔴 Runtime 7.7 — Novo SDK

Uma das principais evoluções do LBF-OS64 BITS está na reformulação do Runtime e de seus componentes.

O SDK foi desenvolvido para facilitar a criação de aplicações nativas, oferecendo componentes reutilizáveis que evitam que o desenvolvedor precise implementar toda a interface e o funcionamento básico de cada aplicação.

A ideia é permitir que o programador concentre seus esforços na lógica do software, utilizando os componentes disponibilizados pelo Runtime.

### Objetivos do novo SDK

- Componentes reutilizáveis.
- Interface gráfica padronizada.
- Organização e modularidade.
- Facilidade de manutenção.
- Redução da complexidade de programação.
- Integração com os recursos do sistema.
- Desenvolvimento assistido por Inteligência Artificial.

O objetivo é democratizar a criação de software dentro do LBF-OS64 BITS.

Com os componentes do Runtime e o auxílio de uma IA, novos desenvolvedores poderão criar aplicações com muito mais facilidade e rapidez.

## ⏱️ TimeLab v1.3 — Diagnóstico de Temporização

O TimeLab é uma ferramenta nativa desenvolvida para analisar o comportamento do sistema de temporização do LBF-OS64 BITS.

Seu objetivo é verificar a frequência real do timer, acompanhar os intervalos entre interrupções, medir variações de temporização e testar a precisão das operações de espera do sistema.

### Funcionalidades

| Recurso     | Descrição                                  |
| ----------- | ------------------------------------------ |
| ATUALIZAR   | Atualiza as informações e métricas         |
| AUTO        | Ativa ou desativa a atualização automática |
| CALIBRAR    | Executa a calibração do timer              |
| CICLO       | Controla o modo de coleta contínua         |
| ZERAR       | Reinicia os contadores                     |
| TESTE SLEEP | Executa testes de precisão do sys_sleep    |
| EXPORTAR    | Exporta os resultados                      |
| LIMPAR      | Limpa o registro de eventos                |

### Métricas monitoradas

- Taxa real do timer em Hz.
- Período real das interrupções.
- Jitter e desvio em relação à média.
- Estabilidade da temporização.
- Intervalos mínimos, médios e máximos entre IRQs.
- Custo da instrumentação.
- Contadores de interrupções e chamadas.
- Frequência calibrada do TSC.

### Teste de precisão do sys_sleep

O aplicativo também permite testar diferentes intervalos de espera:

- 1 ms
- 5 ms
- 10 ms
- 16 ms
- 20 ms
- 50 ms
- 100 ms
- 200 ms

Os resultados são apresentados individualmente, permitindo comparar o tempo solicitado com o comportamento observado.

**Importante:** os valores apresentados são medições da sessão de teste e podem variar conforme o hardware e as condições de execução.

O TimeLab permite investigar o comportamento da temporização, identificar variações e acompanhar a evolução das correções realizadas no Kernel.

## 🧠 MemInfo v2.0 — Monitor de Memória

O MemInfo permite acompanhar o comportamento da memória física administrada pelo PMM.

### Funcionalidades

- Memória física total.
- Memória em utilização.
- Memória livre.
- Pico de utilização da sessão.
- Histórico de consumo.
- Gráfico de utilização.
- Registro de eventos.
- Atualização automática.
- Teste de memória.
- Registro de baseline.
- Exportação dos resultados.

A ferramenta permite acompanhar o consumo de memória e observar o comportamento das aplicações durante a execução.

## 🎮 Runtime de Jogos

O LBF-OS64 BITS possui seis jogos nativos desenvolvidos para exercitar os recursos gráficos, o teclado, a temporização, a memória, os arquivos e as chamadas de sistema.

Todos utilizam uma arquitetura gráfica própria, com janelas independentes, painéis de informações, mecânicas específicas e armazenamento de recordes.

### Jogos disponíveis

**1. Arkanoid v2.0**

- Oito fases.
- Blocos com diferentes resistências.
- Power-ups.
- Multibola.
- Canhão laser.
- Sistema de combos.
- Recordes persistentes.

**2. Space Invaders v2.2**

- Oito formações de inimigos.
- Quatro tipos de aliens.
- Movimento sincronizado com efeitos sonoros.
- UFO com bônus.
- Power-ups.
- Recordes persistentes.

**3. Snake v2.0**

- Oito mapas procedurais.
- Diferentes tipos de comida.
- Power-ups.
- Movimento interpolado.
- Animação da cobrinha.
- Recordes persistentes.

**4. Tetris v2.2**

- Rotação SRS com Wall Kick.
- Próximas cinco peças.
- Sistema HOLD.
- Ghost Piece.
- Hard Drop.
- DAS/ARR.
- Recordes persistentes.

**5. Bomberman v2.0**

- Explosões em cadeia.
- Power-ups.
- Inteligências artificiais.
- Porta escondida.
- Movimento contínuo.
- Recordes persistentes.

**6. Top Gear v1.1**

- Motor gráfico pseudo-3D.
- Curvas e elevações.
- Oito pistas temáticas.
- Carros rivais.
- Sistema de nitro.
- Quatro marchas.
- Controle de acelerador e freio.

## 🔍 ScanDisk v3.5 — Diagnóstico de Disco

O ScanDisk é uma ferramenta de diagnóstico desenvolvida para verificar a integridade do sistema de arquivos FAT32 e dos arquivos utilizados pelo Runtime_Banco.

### Funcionalidades

| Opção         | Função                                               |
| ------------- | ---------------------------------------------------- |
| INVENTÁRIO    | Lista os arquivos e diretórios                       |
| LEITURA       | Testa a leitura dos arquivos                         |
| BANCOS        | Verifica bancos e estruturas das tabelas             |
| ÓRFÃOS        | Identifica arquivos e estruturas sem correspondência |
| DRIVER        | Compara operações de leitura                         |
| ESCRITA       | Executa testes de gravação e leitura                 |
| ESCANEAR TUDO | Executa a sequência completa de diagnósticos         |
| EXPORTAR      | Gera relatório em arquivo TXT                        |

O diagnóstico apresenta resultados, alertas e falhas encontrados durante os testes.

O ScanDisk realiza auditorias lógicas. A inspeção direta de estruturas da FAT em nível de cluster depende da implementação das futuras syscalls SYS_FATINFO e SYS_FATMAP.

## 🔌 UART Lab v2.1 — Monitor Serial

Ferramenta nativa para comunicação e monitoramento de portas seriais UART.

### Funcionalidades

- Seleção da porta serial.
- Configuração de Baud Rate.
- Configuração do final de linha.
- Leitura automática.
- Envio de comandos.
- Recepção de dados RX.
- Transmissão TX.
- Modo texto.
- Contadores de transmissão e recepção.
- Registro de comunicação.
- Limpeza do log.

Permite utilizar o LBF-OS64 BITS para comunicação com dispositivos externos e testes de hardware.

## 🗄️ Runtime_Banco — Sistema de Banco de Dados

O Runtime_Banco possui ferramentas nativas para criação, gerenciamento, alteração, teste, backup e diagnóstico de bancos de dados.

O conjunto é integrado ao Explorer através do **BancoHub.elf**, que centraliza o acesso às ferramentas.

### Aplicações disponíveis

**BancoHub.elf — Gerenciador central**

Centraliza o acesso às ferramentas do banco de dados e permite abrir e administrar as aplicações.

**Studio.elf — Criação e gerenciamento**

- Criar bancos de dados.
- Criar tabelas.
- Definir campos.
- Configurar tipos de dados.
- Definir chaves primárias.
- Criar registros.

**Agenda.elf — Teste do banco**

Aplicação utilizada para testar a criação, gravação, leitura e utilização dos registros.

**Alter.elf — Alteração de tabelas**

- Localizar tabelas existentes.
- Renomear campos.
- Alterar tipos.
- Redimensionar campos.
- Excluir campos.
- Adicionar novos campos.

**Backup.elf — Backup e restauração**

Permite criar cópias de segurança e restaurar bancos de dados.

**Recover.elf — Diagnóstico e recuperação**

Permite verificar a estrutura dos bancos, identificar inconsistências, conferir o número mágico das tabelas e executar diagnósticos.

## ⚙️ Arquitetura e correções do Kernel

Durante o desenvolvimento das aplicações e ferramentas de diagnóstico, foram identificados problemas reais nas camadas inferiores do sistema.

As correções foram incorporadas ao Kernel e ao driver FAT32.

### Correção na passagem dos argumentos das syscalls

Foi identificado um problema na leitura do quarto argumento durante o tratamento das chamadas de sistema.

O mecanismo de chamada utilizava R10, enquanto o handler estava buscando o argumento na posição incorreta da pilha.

A correção restabeleceu a passagem correta dos argumentos para operações como:

- SYS_FATREADAT.
- SYS_FATWRITEAT.

Essa correção também beneficia futuras syscalls que utilizem quatro argumentos.

### Correção no driver FAT32

Foi corrigido um problema em que uma leitura incompleta poderia retornar sucesso mesmo sem preencher todo o buffer solicitado.

As melhorias incluem:

- Validação da quantidade efetivamente lida.
- Tratamento de fim prematuro da cadeia de clusters.
- Detecção de inconsistências.
- Liberação de memória nos caminhos de erro.
- Melhor controle das operações de gravação.
- Tratamento correto de arquivos vazios.

### Evolução do suporte EHCI

O desenvolvimento do EHCI também faz parte da evolução da infraestrutura do Kernel.

A integração foi trabalhada para disponibilizar os recursos USB às aplicações nativas, incluindo:

- Terminal OS.
- Gerenciador de Arquivos em ambiente gráfico.

Essa integração permite que o suporte USB seja utilizado em diferentes ambientes do sistema, aproximando a infraestrutura de hardware das aplicações Ring 3.

## 📐 Arquitetura Gráfica e Desenvolvimento

Durante a construção dos jogos e aplicações, foram estabelecidas regras importantes para o funcionamento do SDK gráfico.

- Dividir fundos grandes em faixas.
- Não desenhar sobre a janela inteira.
- Preservar a barra de título e os controles da janela.
- Utilizar quatro retângulos para construir bordas.
- Respeitar a ordem de renderização e flush.
- Manter o movimento independente de variações na velocidade de processamento.
- Utilizar estados persistentes de teclado quando necessário.

Essas regras ajudam a manter a consistência visual e o funcionamento das aplicações.

## 🛠️ Ambiente de Desenvolvimento

O projeto utiliza ferramentas tradicionais de desenvolvimento para gerar o Kernel e as aplicações nativas.

### Ferramentas principais

- GCC.
- NASM.
- Linker ELF.
- Linguagem C.
- Assembly x86-64.
- VirtualBox para testes e execução.

As aplicações são desenvolvidas para a arquitetura e as interfaces próprias do LBF-OS64 BITS.

## 🧪 Filosofia de Desenvolvimento

O LBF-OS64 BITS segue uma filosofia na qual cada componente desenvolvido também serve para validar e melhorar o próprio sistema operacional.

Os jogos exercitam os recursos gráficos, o teclado, o áudio, a temporização e o armazenamento.

O ScanDisk verifica as operações do sistema de arquivos.

O MemInfo acompanha a memória física.

O TimeLab investiga o comportamento das interrupções e da temporização.

O UART Lab permite testar a comunicação serial.

O Runtime_Banco exercita a persistência e a integridade dos dados.

O suporte EHCI amplia a integração com dispositivos USB e permite utilizar os recursos de armazenamento USB nas aplicações nativas.

Essa abordagem permite identificar problemas reais, compreender suas causas e aperfeiçoar as diferentes camadas do sistema.

**Construir aplicações reais, testar os recursos, identificar problemas e evoluir cada camada do sistema.**

Essa é a proposta do LBF-OS64 BITS.

## 🔮 Próximos passos

O desenvolvimento continua com foco na evolução da arquitetura, estabilidade e expansão dos recursos.

Entre as áreas de evolução estão:

- Continuidade da evolução do SDK Runtime.
- Expansão dos componentes gráficos.
- Melhorias no gerenciamento de memória.
- Evolução das ferramentas de diagnóstico.
- Implementação de SYS_FATINFO e SYS_FATMAP.
- Melhorias no suporte a dispositivos USB.
- Expansão do conjunto de aplicações nativas.
- Facilitar ainda mais a criação de software com auxílio de IA.

## 🤝 Contribuição

Contribuições, testes, sugestões e melhorias são bem-vindos!

Você pode:

- Clonar o repositório.
- Testar o sistema operacional.
- Testar os jogos e aplicações.
- Investigar problemas no Kernel.
- Melhorar os componentes do Runtime.
- Desenvolver novas ferramentas.
- Criar novos softwares.
- Contribuir com documentação e correções.

Se encontrar algum problema, abra uma Issue descrevendo o comportamento observado e, se possível, os passos para reproduzi-lo.

---

\<p align="center">
&#x20; \<strong>LBF-OS64 BITS\</strong>\<br />
&#x20; Sistema operacional construído do zero.\<br />\<br />
&#x20; Kernel • Memory • FAT32 • EHCI • USB • Explorer • Runtime 7.8 • SDK • Games • Database • MemInfo • TimeLab • Diagnostics
\</p>

**Tecnologia aberta ao conhecimento, construída com transparência e desenvolvida para o futuro.**
