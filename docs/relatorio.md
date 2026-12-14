<div align="center">

**UNIVERSIDADE TECNOLÓGICA FEDERAL DO PARANÁ – CAMPUS CAMPO MOURÃO**
**DEPARTAMENTO ACADÊMICO DE COMPUTAÇÃO – DACOM**
**BACHARELADO EM CIÊNCIA DA COMPUTAÇÃO**

<br><br>

Ana Luiza S. Macowski – RA: 2251574
Felipe Evangelista Gomes – RA: 2551454
Paulo Henrique Salvadori Junior – RA: 2707330

<br><br><br>

# CONTROLADOR DE SEMÁFORO VIRTUAL:
## UM DRIVER DE DISPOSITIVO DE CARACTERE COMO MÓDULO DO NÚCLEO LINUX

<br><br>

Relatório técnico do projeto “Escrevendo módulos do núcleo Linux”, apresentado à disciplina BCC5002 – Sistemas Operacionais, ministrada pelo Prof. Rodrigo Campiolo.

<br><br><br>

Campo Mourão
13 de dezembro de 2026

</div>

---

## 1. Introdução

O núcleo (kernel) de um sistema operacional é a camada de software que gerencia diretamente o hardware e oferece serviços às aplicações. No Linux, boa parte dessa funcionalidade pode ser acrescentada ao kernel em execução por meio de **módulos carregáveis** (*Loadable Kernel Modules*, LKM), sem recompilar nem reiniciar o sistema. Drivers de dispositivo são o exemplo mais comum: eles traduzem chamadas de sistema genéricas (`open`, `read`, `write`, `ioctl`, `close`) em operações sobre um dispositivo específico.

Programar dentro do kernel é diferente de programar em espaço de usuário. Não há biblioteca padrão de C, um erro de ponteiro pode derrubar o sistema inteiro, a memória do usuário não pode ser acessada diretamente e o código pode ser executado simultaneamente por vários processos e por rotinas de interrupção. Por isso, conceitos estudados na disciplina, como chamadas de sistema, concorrência, exclusão mútua, temporizadores e gerenciamento de recursos, aparecem de forma concreta.

Este relatório descreve o desenvolvimento de um **controlador de semáforo de trânsito virtual**, implementado como driver de dispositivo de caractere. O dispositivo simula um semáforo cujo sinal muda sozinho (verde, amarelo, vermelho) segundo durações configuráveis, e expõe seu estado, sua configuração e estatísticas de uso por meio de `/dev/semaforo`, `/proc/semaforo` e comandos `ioctl`.

## 2. Descrição da atividade

A atividade pede o desenvolvimento, em equipes de três pessoas, de um módulo do núcleo Linux que implemente um driver para um dispositivo virtual, atendendo aos seguintes requisitos:

1. módulo carregável do kernel escrito em C;
2. interface em `/proc` para configuração e consulta dos parâmetros do dispositivo;
3. arquivo de dispositivo em `/dev` para interação com aplicações de usuário;
4. operações `open()`, `release()`, `read()` e `write()`;
5. pelo menos três comandos `ioctl`;
6. programa em C que interaja com o dispositivo por `/dev`;
7. consistência dos dados em acessos concorrentes;
8. tratamento de erros e validação dos parâmetros recebidos;
9. estatísticas de utilização do dispositivo;
10. remoção correta de todos os recursos ao finalizar o módulo.

Entre os dispositivos sugeridos, a equipe escolheu o **controlador de semáforo virtual**, cujas operações são: configurar a duração de cada sinal; consultar o estado atual (verde, amarelo ou vermelho); iniciar, pausar e reiniciar o ciclo; e contabilizar as mudanças de estado. O código foi mantido em um repositório no GitHub, com tarefas divididas em *issues* entre os integrantes.

## 3. Métodos

### 3.1 Ambiente e ferramentas

* Sistema: Ubuntu 24.04 com kernel Linux 7.0.0-44-generic e headers do kernel instalados (`linux-headers-$(uname -r)`), GCC 13.3.
* Compilação do módulo com o sistema **Kbuild** do próprio kernel (`make -C /lib/modules/$(uname -r)/build M=$(PWD)/kernel modules`).
* Programas de usuário compilados com `gcc -Wall -Wextra`.
* Controle de versão com Git/GitHub; cada funcionalidade em uma *issue* e em commits separados.
* Mensagens do driver acompanhadas com `dmesg`.

### 3.2 Organização do código

| Arquivo | Conteúdo |
|---|---|
| `kernel/semaforo_driver.c` | o driver: estado, timer, `file_operations`, `proc_ops`, `ioctl`, init/exit |
| `kernel/semaforo_ioctl.h` | comandos `ioctl` e structs, incluído também pelos programas de usuário |
| `user/cli_semaforo.c` | cliente em C com menu e subcomandos |
| `user/teste_concorrencia.c` | teste de estresse com processos e threads |
| `scripts/load.sh`, `unload.sh`, `testes.sh` | carga, descarga e bateria de testes |

### 3.3 Estrutura de dados do dispositivo

Todo o estado do dispositivo fica em uma única instância de `struct semaforo_dev`:

* identificação e registro: `dev_t dev_num`, `struct cdev`, `struct class`, `struct device`, `proc_dir_entry`;
* sincronização: `struct mutex cmd_mutex` e `spinlock_t state_lock`;
* temporização: `struct timer_list timer`;
* estado: sinal atual (`enum semaforo_state`), indicador `running` e indicador `exiting` (descarga em andamento);
* configuração: durações de verde, amarelo e vermelho, em segundos;
* estatísticas: total de transições, transições por tipo, ciclos completos, aberturas (total e ativas), leituras e escritas separadas por `/dev` e `/proc`, e chamadas `ioctl`.

### 3.4 Inicialização e finalização do módulo

A função `semaforo_init` (registrada com `module_init`) executa, em ordem:

1. inicializa o mutex, o spinlock e o timer (`timer_setup`) e coloca os valores padrão (verde 5 s, amarelo 2 s, vermelho 5 s, ciclo pausado);
2. reserva dinamicamente um número *major/minor* com `alloc_chrdev_region`;
3. associa as `file_operations` a um `cdev` e o registra com `cdev_add`;
4. cria a classe (`class_create`) e o nó `/dev/semaforo` (`device_create`), que o *udev* materializa no sistema de arquivos;
5. cria `/proc/semaforo` com `proc_create`.

Se qualquer etapa falhar, a função desfaz as etapas anteriores na ordem inversa, usando a técnica de rótulos `goto err_*` recomendada no kernel, e retorna o código de erro. Assim, uma falha parcial não deixa recursos alocados.

A função `semaforo_exit` (registrada com `module_exit`) remove primeiro as interfaces (`proc_remove`, `device_destroy`, `class_destroy`, `cdev_del`, `unregister_chrdev_region`), para que nenhum novo acesso comece. Em seguida, marca `exiting = true` sob o spinlock e encerra o timer com `timer_shutdown_sync`, que espera um callback em execução terminar e impede que o timer seja rearmado. Por último, destrói o mutex. Como o `cdev` tem `owner = THIS_MODULE`, o kernel recusa o `rmmod` enquanto houver algum descritor aberto para `/dev/semaforo`.

### 3.5 Máquina de estados e temporizador

O ciclo é uma máquina de estados de três estados:

```text
        green_sec            yellow_sec            red_sec
VERDE ────────────▶ AMARELO ────────────▶ VERMELHO ────────────▶ VERDE (ciclo completo)
```

O temporizador é um `struct timer_list`. Quando o ciclo está ativo, `semaforo_arm_timer_locked` agenda o próximo disparo para `jiffies + msecs_to_jiffies(duração × 1000)`. Ao expirar, o kernel executa `semaforo_timer_cb` em contexto de *softirq*. O callback adquire o spinlock, avança para o próximo estado, incrementa os contadores correspondentes (por exemplo, `vermelho→verde` também incrementa `ciclos_completos`), rearma o timer com a duração do novo sinal e libera o lock. Se o ciclo foi pausado ou o módulo está sendo descarregado, o callback retorna sem rearmar.

Uma alteração de duração passa a valer na próxima troca de sinal, sem interromper o sinal atual.

As operações de controle são:

| Operação | Comportamento |
|---|---|
| iniciar (`start`, `INICIAR`) | `running = true` e arma o timer a partir do sinal atual; não faz nada se já está ativo |
| pausar (`pause`, `PAUSAR`) | `running = false` e cancela o timer de forma síncrona; o sinal atual é mantido |
| reiniciar (`restart`, `REINICIAR`) | cancela o timer, volta ao VERDE e reinicia o ciclo, mantendo durações e estatísticas |
| restaurar (`reset`) | para o ciclo e restaura durações padrão e contadores de transição |

### 3.6 Operações de arquivo (`/dev/semaforo`)

* **`open`/`release`:** atualizam os contadores de aberturas totais e ativas.
* **`read`:** tira um *snapshot* do dispositivo, formata um relatório textual e copia para o usuário com `copy_to_user`, respeitando o deslocamento `*ppos`. Isso permite leituras parciais (por exemplo, byte a byte) e devolve 0 no fim do arquivo, como `cat` espera. A leitura só é contada uma vez por abertura (quando `*ppos == 0`).
* **`write`:** recebe um comando textual (`start`, `pause`, `restart`, `reset`, `green=N`, `yellow=N`, `red=N`). O tamanho é validado (`1 ≤ count < 64`), os dados vêm do usuário por `copy_from_user`, espaços e `\n` são removidos com `strim` e o comando é interpretado. Números são convertidos com `kstrtouint`, que rejeita sinais e caracteres extras.

### 3.7 Interface `/proc/semaforo`

Criada com `proc_create` e uma `struct proc_ops`. A leitura usa a interface `seq_file` (`single_open` + `seq_read`), que cuida dos *buffers* e deslocamentos; o conteúdo é o mesmo relatório de `/dev/semaforo`. A escrita reaproveita o mesmo tratador de comandos do `/dev`, o que garante as mesmas regras de validação nos dois caminhos. As estatísticas distinguem acessos por `/dev` e por `/proc`.

### 3.8 Comandos `ioctl`

O arquivo `kernel/semaforo_ioctl.h` é compartilhado entre o driver e os programas de usuário, de modo que os dois lados usam exatamente as mesmas definições. Os comandos são construídos com as macros `_IO`, `_IOR` e `_IOW`, que codificam no número do comando o *magic number* (`'S'`), um número sequencial, a direção da transferência e o tamanho do argumento. As structs usam apenas tipos de tamanho fixo (`__u32`, `__u64`) e não têm *padding* implícito; por isso o mesmo layout vale para processos de 32 e 64 bits (`compat_ioctl = compat_ptr_ioctl`).

| Comando | Macro | Função |
|---|---|---|
| `SEMAFORO_IOC_SET_DURACOES` | `_IOW` | define as três durações de uma vez |
| `SEMAFORO_IOC_GET_DURACOES` | `_IOR` | consulta as durações |
| `SEMAFORO_IOC_CONTROLE` | `_IOW` | `INICIAR`, `PAUSAR` ou `REINICIAR` o ciclo |
| `SEMAFORO_IOC_GET_STATUS` | `_IOR` | estado atual e todas as estatísticas |
| `SEMAFORO_IOC_ZERAR_STATS` | `_IO` | zera os contadores de estatística |

O tratador `semaforo_ioctl` primeiro confere se o *magic number* e o número do comando pertencem ao driver; caso contrário, retorna `-ENOTTY`, como manda a convenção do kernel. Em `SET_DURACOES`, a struct inteira é copiada do usuário e **todas** as durações são validadas antes de qualquer alteração. Assim, uma entrada parcialmente inválida não modifica o dispositivo, e as três durações são gravadas juntas dentro do spinlock, de modo que nenhum leitor observa uma combinação misturada. Nas consultas, a struct de saída é zerada com `memset` antes de ser preenchida, para não vazar bytes da pilha do kernel ao usuário.

### 3.9 Concorrência e sincronização

O mesmo estado é acessado por vários contextos ao mesmo tempo:

* processos e threads diferentes chamando `read`, `write` e `ioctl` em `/dev` e `/proc`;
* o callback do timer, executado em *softirq*, que interrompe qualquer um desses contextos.

Foram usados dois mecanismos complementares:

1. **`spinlock_t state_lock`**, adquirido com `spin_lock_irqsave`. Protege o estado, as durações e todos os contadores. O spinlock é necessário porque o callback do timer roda em contexto atômico e não pode dormir; desabilitar as interrupções locais evita que o callback interrompa, na mesma CPU, um processo que já detém o lock, o que causaria *deadlock*. As seções críticas são curtas e sem chamadas que dormem: a formatação de texto e o `copy_to_user` acontecem fora delas, sobre um *snapshot*.
2. **`struct mutex cmd_mutex`** serializa os comandos que mudam o estado (escritas e `ioctl` de configuração/controle). Pausar e reiniciar precisam chamar `timer_delete_sync`, que **espera** o callback terminar. Essa espera não pode ocorrer com o spinlock retido, porque o callback tenta adquirir o mesmo spinlock. O mutex garante que dois comandos não se intercalem enquanto o spinlock é liberado para essa espera. O mutex é obtido com `mutex_lock_interruptible`, de modo que um processo esperando pode ser interrompido por um sinal (`-ERESTARTSYS`).

### 3.10 Tratamento de erros e validação

| Situação | Retorno |
|---|---|
| comando textual desconhecido, vazio ou com 64 bytes ou mais | `-EINVAL` |
| duração fora de `[1, 3600]` s, não numérica ou negativa | `-EINVAL` |
| ação de controle inválida ou campo `reservado ≠ 0` | `-EINVAL` |
| ponteiro de usuário inválido em `read`/`write`/`ioctl` | `-EFAULT` |
| comando `ioctl` de outro driver ou inexistente | `-ENOTTY` |
| sinal recebido enquanto aguarda o mutex | `-ERESTARTSYS` (o usuário vê `EINTR`) |
| falha em qualquer etapa do `init` | código de erro da etapa, com rollback |

Entradas rejeitadas são registradas com `pr_warn` no log do kernel.

### 3.11 Programas de usuário

O **`cli_semaforo`** usa apenas `open`, `read`, `write`, `ioctl` e `close`. Sem argumentos, apresenta um menu interativo; com argumentos, executa subcomandos (`status`, `info`, `duracoes V A R`, `iniciar`, `pausar`, `reiniciar`, `zerar`, `enviar "<cmd>"`, `monitor N ms`). O subcomando `testar-erros` executa, contra o driver real, uma bateria que verifica se cada entrada inválida devolve o `errno` esperado e se o estado do dispositivo permanece inalterado.

O **`teste_concorrencia`** inicia o ciclo e cria *P* processos com *T* threads cada. Durante *S* segundos, cada thread repete `SET_DURACOES` (sempre com as três durações iguais), `GET_DURACOES`, `GET_STATUS`, escrita em `/dev` e em `/proc` e leitura de ambos. As durações ficam entre 1 e 3 s e o teste dura pelo menos 4 s, então o callback do timer troca de sinal enquanto as threads usam o dispositivo. O número de iterações feitas por todas as threads é somado em memória compartilhada entre os processos (`mmap` com `MAP_SHARED` e soma atômica). O programa verifica:

* que nenhuma leitura de durações encontra valores diferentes entre si (atomicidade da atualização);
* invariantes do estado (`transições = soma das transições por tipo`, `ciclos completos = vermelho→verde`);
* que os contadores finais são exatamente iguais ao número de operações feitas, isto é, que nenhum incremento foi perdido por condição de corrida;
* que houve ao menos uma troca de sinal pelo timer durante o teste.

Uma primeira versão do teste usava um número fixo de iterações e terminava em menos de 1 s, antes da primeira troca de sinal, o que deixava de exercitar a concorrência com o timer. Por isso ele passou a ser limitado por tempo. Pelo mesmo motivo, as mensagens de abertura e fechamento do dispositivo passaram de `pr_info` para `pr_debug`: o teste abre o dispositivo dezenas de milhares de vezes e inundava o log do kernel.

### 3.12 Bateria de testes

O script `scripts/testes.sh` (executado como root) automatiza: ciclos repetidos de `insmod`/`rmmod`, conferindo a criação e remoção de `/dev/semaforo`, `/proc/semaforo`, `/sys/class/semaforo_class` e da entrada em `/proc/devices`; testes funcionais de cada operação; os testes de erro; o teste de concorrência; tentativa de `rmmod` com o dispositivo aberto; e a análise do `dmesg` (e do `kmemleak`, quando disponível) em busca de `BUG`, `WARNING` ou `Oops`.

## 4. Resultados (solução)

Os testes foram executados no ambiente descrito na seção 3.1, com os comandos `make` e `sudo ./scripts/testes.sh`. As saídas abaixo foram copiadas do terminal.

### 4.1 Carregamento do módulo

```text
$ sudo ./scripts/load.sh
Carregando módulo /home/felipe/Documentos/bcc/sistema-operacional/trabalho/BCC5002-semaforo-kernel-module/kernel/semaforo_driver.ko...
Dispositivo criado em /dev/semaforo (permissões ajustadas para 666).
Interface procfs criada em /proc/semaforo.
Últimas mensagens do kernel (dmesg):
[45211.459955] semaforo_driver: modulo carregado: /dev/semaforo (major=505, minor=0) e /proc/semaforo
```

O kernel atribuiu dinamicamente o *major* 505 (com *minor* 0) ao dispositivo, o *udev* criou `/dev/semaforo` e o driver criou `/proc/semaforo`.

### 4.2 Funcionamento do ciclo

```text
$ ./user/cli_semaforo duracoes 2 1 2
Duracoes configuradas: verde=2 amarelo=1 vermelho=2
$ ./user/cli_semaforo iniciar
Ciclo iniciado.
$ ./user/cli_semaforo monitor 8 1000
[  1] VERDE    ciclo=ATIVO   transicoes=0 ciclos=0
[  2] VERDE    ciclo=ATIVO   transicoes=0 ciclos=0
[  3] VERDE    ciclo=ATIVO   transicoes=0 ciclos=0
[  4] AMARELO  ciclo=ATIVO   transicoes=1 ciclos=0
[  5] VERMELHO ciclo=ATIVO   transicoes=2 ciclos=0
[  6] VERMELHO ciclo=ATIVO   transicoes=2 ciclos=0
[  7] VERDE    ciclo=ATIVO   transicoes=3 ciclos=1
[  8] VERDE    ciclo=ATIVO   transicoes=3 ciclos=1
```

O semáforo percorreu VERDE → AMARELO → VERMELHO → VERDE sozinho, pelo temporizador do kernel. Como o monitor lê uma vez por segundo, o verde (2 s) aparece em três leituras: a troca ocorreu logo após a leitura de 2 s.

```text
$ cat /proc/semaforo
Estado: AMARELO
Sinal atual: AMARELO
Ciclo: ATIVO
Duracoes (s): verde=2, amarelo=1, vermelho=2
Transicoes: 7 (verde->amarelo=3, amarelo->vermelho=2, vermelho->verde=2)
Ciclos completos: 2
Aberturas (/dev): total=3, ativas=0
Leituras: total=1 (dev=0, proc=1)
Escritas: total=0 (dev=0, proc=0)
Chamadas ioctl: 10
```

As estatísticas são consistentes: 7 transições = 3 + 2 + 2, 2 ciclos completos = transições vermelho → verde, e 10 chamadas `ioctl` = 1 (`duracoes`) + 1 (`iniciar`) + 8 (`monitor`).

### 4.3 Validação e tratamento de erros

```text
$ ./user/cli_semaforo testar-erros
== ioctl: validacao de parametros ==
  [ OK ] SET_DURACOES verde=0                                       -> EINVAL
  [ OK ] SET_DURACOES vermelho=3601 (acima do maximo)               -> EINVAL
  [ OK ] SET_DURACOES amarelo=UINT32_MAX                            -> EINVAL
  [ OK ] SET_DURACOES com campo reservado != 0                      -> EINVAL
  [ OK ] duracoes inalteradas apos entradas invalidas
  [ OK ] CONTROLE acao=0                                            -> EINVAL
  [ OK ] CONTROLE acao=99                                           -> EINVAL
== ioctl: ponteiros invalidos ==
  [ OK ] GET_STATUS com ponteiro NULL                               -> EFAULT
  [ OK ] GET_STATUS com ponteiro 0x1                                -> EFAULT
  [ OK ] GET_DURACOES com ponteiro de kernel                        -> EFAULT
  [ OK ] SET_DURACOES com ponteiro NULL                             -> EFAULT
  [ OK ] CONTROLE com ponteiro NULL                                 -> EFAULT
  [ OK ] duracoes inalteradas apos ponteiros invalidos
== ioctl: comandos invalidos ==
  [ OK ] magic number diferente (_IO('X', 1))                       -> ENOTTY
  [ OK ] numero de comando 0                                        -> ENOTTY
  [ OK ] numero de comando acima de MAXNR                           -> ENOTTY
  [ OK ] numero valido com direcao/tamanho errados                  -> ENOTTY
== ioctl: valores-limite aceitos ==
  [ OK ] SET_DURACOES todos = minimo (1 s)                          -> sucesso
  [ OK ] SET_DURACOES todos = maximo (3600 s)                       -> sucesso
  [ OK ] PAUSAR                                                     -> sucesso
  [ OK ] PAUSAR novamente (idempotente)                             -> sucesso
  [ OK ] INICIAR                                                    -> sucesso
  [ OK ] INICIAR novamente (idempotente)                            -> sucesso
  [ OK ] REINICIAR                                                  -> sucesso
  [ OK ] apos REINICIAR: sinal VERDE e ciclo ATIVO
== write(): comandos textuais invalidos ==
  [ OK ] write "foo"                                                -> EINVAL
  [ OK ] write "green=0"                                            -> EINVAL
  [ OK ] write "red=3601"                                           -> EINVAL
  [ OK ] write "yellow=abc"                                         -> EINVAL
  [ OK ] write "green=" (sem valor)                                 -> EINVAL
  [ OK ] write "green=-5"                                           -> EINVAL
  [ OK ] write apenas espacos                                       -> EINVAL
  [ OK ] write com ponteiro invalido                                -> EFAULT
== write(): tamanho no limite do buffer (64 bytes) ==
  [ OK ] write com 63 bytes (maximo aceito)                         -> sucesso
  [ OK ] write com 64 bytes (excede o buffer)                       -> EINVAL
== read(): leituras parciais e fim de arquivo ==
  [ OK ] leitura byte a byte reconstroi o relatorio completo
  [ OK ] read apos EOF retorna 0                                    -> sucesso
  [ OK ] read com ponteiro invalido                                 -> EFAULT

Resultado: 38 ok, 0 falha(s)
```

```text
$ echo green=0 > /proc/semaforo
bash: linha 1: echo: erro de escrita: Argumento inválido
```

O driver retornou `-EINVAL`, que o shell exibe como "Argumento inválido" (sistema em português), e a configuração não foi alterada.

### 4.4 Concorrência

```text
$ ./user/teste_concorrencia 4 8 6
Teste de concorrencia: 4 processos x 8 threads durante 6 s
Iteracoes completas: 1878613 (313102/s)
Erros de syscall/violacoes nas threads: nenhum
Conferencia dos contadores (nenhum incremento pode ser perdido):
  [ OK ] chamadas_ioctl         esperado=5635842    obtido=5635842
  [ OK ] escritas_dev           esperado=1878613    obtido=1878613
  [ OK ] escritas_proc          esperado=1878613    obtido=1878613
  [ OK ] leituras_dev           esperado=1878613    obtido=1878613
  [ OK ] leituras_proc          esperado=1878613    obtido=1878613
  [ OK ] aberturas_total        esperado=1878645    obtido=1878645
  [ OK ] aberturas_ativas       esperado=1          obtido=1
  [ OK ] transicoes (soma)      esperado=3          obtido=3
  [ OK ] transicoes do timer    minimo=1            obtido=3
RESULTADO: OK
```

Em 6 segundos, 32 threads distribuídas em 4 processos executaram quase 1,9 milhão de iterações (cerca de 13 milhões de chamadas de sistema sobre o dispositivo), enquanto o timer trocava de sinal. Nenhuma leitura encontrou as três durações parcialmente atualizadas, nenhuma invariante foi violada e todos os contadores do driver bateram exatamente com o número de operações feitas: nenhum incremento foi perdido. Isso evidencia que o spinlock e o mutex garantem a consistência dos dados sob acesso concorrente.

### 4.5 Liberação de recursos

```text
$ sudo ./scripts/testes.sh

== 1. Ciclos de insmod/rmmod (10 vezes) ==
  [ OK ] 10 ciclos sem falhas e sem recursos remanescentes
...
== 5. Remoção com dispositivo em uso ==
  [ OK ] rmmod recusado com descritor aberto

== 6. Descarga final e verificação do kernel ==
  [ OK ] rmmod final
  [ OK ] todos os recursos liberados (/dev, /proc, /sys/class, chrdev)
  [ OK ] dmesg sem BUG/WARNING/Oops (2930 linhas do módulo)
  [INFO] kmemleak indisponível neste kernel (CONFIG_DEBUG_KMEMLEAK); verificação pulada

Resumo: 22 ok, 0 falha(s)
```

Após dez ciclos de carga e descarga, e após o uso intenso descrito acima, o `rmmod` removeu `/dev/semaforo`, `/proc/semaforo`, a classe em `/sys/class` e o número de dispositivo em `/proc/devices`, sem nenhuma mensagem de erro do kernel. Enquanto havia um descritor aberto, o kernel recusou a remoção do módulo, como esperado pelo uso de `owner = THIS_MODULE`. A verificação com `kmemleak` não foi feita porque o kernel de distribuição usado não tem essa opção habilitada.

### 4.6 Atendimento aos requisitos

| # | Requisito | Onde está implementado |
|---|---|---|
| 1 | Módulo carregável em C | `semaforo_init`/`semaforo_exit`, `module_init`/`module_exit` |
| 2 | Interface `/proc` | `semaforo_proc_ops`: leitura via `seq_file` e escrita de comandos |
| 3 | Arquivo em `/dev` | `alloc_chrdev_region`, `cdev_add`, `class_create`, `device_create` |
| 4 | `open`/`release`/`read`/`write` | `semaforo_fops` |
| 5 | ≥ 3 `ioctl` | 5 comandos em `semaforo_ioctl.h` (`_IO`, `_IOR`, `_IOW`) |
| 6 | Programa em C | `user/cli_semaforo.c` e `user/teste_concorrencia.c` |
| 7 | Consistência concorrente | `spinlock` + `mutex`, snapshot, verificado por `teste_concorrencia` |
| 8 | Erros e validação | seção 3.10, verificado por `cli_semaforo testar-erros` |
| 9 | Estatísticas | transições, ciclos, aberturas, leituras, escritas, ioctl (`GET_STATUS` e `/proc`) |
| 10 | Liberação de recursos | `semaforo_exit`, rollback no `init`, ciclos de `insmod`/`rmmod` no `testes.sh` |

## 5. Conclusão

O projeto resultou em um driver de dispositivo de caractere funcional que atende aos dez requisitos do trabalho. O semáforo virtual troca de sinal sozinho por meio de um temporizador do kernel, pode ser configurado e controlado por três interfaces (escrita textual em `/dev` e `/proc` e cinco comandos `ioctl`) e mantém estatísticas de uso.

O principal aprendizado foi lidar com a concorrência dentro do kernel. O callback do temporizador, executado em contexto atômico, impôs o uso de spinlock com interrupções desabilitadas. A necessidade de esperar o término desse callback ao pausar o ciclo exigiu um segundo nível de sincronização (mutex), com o cuidado de nunca esperar o timer segurando o spinlock. Também ficou clara a importância da separação entre memória do kernel e do usuário (`copy_from_user`/`copy_to_user`), da validação completa antes de alterar o estado e da liberação ordenada dos recursos, já que um erro nesse nível compromete todo o sistema.

Como trabalhos futuros, seria possível: permitir várias instâncias do dispositivo (vários *minors*, um por cruzamento); oferecer leitura bloqueante que acorde o processo a cada troca de sinal (`wait_queue` e `poll`); e configurar as durações iniciais por parâmetros do módulo (`module_param`).

## 6. Referências

1. SILBERSCHATZ, A.; GALVIN, P. B.; GAGNE, G. **Fundamentos de Sistemas Operacionais**. Capítulo 2, Projetos de Programação: Criando módulos do kernel.
2. SALZMAN, P. J. et al. **The Linux Kernel Module Programming Guide**. Disponível em: <https://sysprog21.github.io/lkmpg/>. Acesso em: 11 nov. 2025.
3. **From Novice to Expert: Building Robust Linux Character Device Drivers**. Disponível em: <https://cbtw.tech/insights/from-novice-to-expert-building-robust-linux-character-device-drivers>. Acesso em: 11 nov. 2025.
4. **Character device drivers**. Linux Kernel Labs. Disponível em: <https://linux-kernel-labs.github.io/refs/heads/master/labs/device_drivers.html>. Acesso em: 11 nov. 2025.
5. MOLLOY, D. **Writing a Linux Kernel Module — Part 1: Introduction**. Disponível em: <http://derekmolloy.ie/writing-a-linux-kernel-module-part-1-introduction/>.
6. **Writing a Simple Linux Kernel Module**. Disponível em: <https://blog.sourcerer.io/writing-a-simple-linux-kernel-module-d9dc3762c234>.
7. CORBET, J.; RUBINI, A.; KROAH-HARTMAN, G. **Linux Device Drivers**. 3. ed. O'Reilly, 2005. Capítulos 2, 3, 5, 6 e 7. Disponível em: <https://lwn.net/Kernel/LDD3/>.
8. **Howto: Display List of Modules or Device Drivers In the Linux Kernel**. Disponível em: <https://www.cyberciti.biz/faq/howto-display-list-of-modules-or-device-drivers-in-the-linux-kernel/>.
9. RED HAT. **Working with Kernel Modules**. Red Hat Enterprise Linux 6 Deployment Guide, cap. 31. Disponível em: <https://access.redhat.com/documentation/en-us/red_hat_enterprise_linux/6/html/deployment_guide/ch-working_with_kernel_modules>.
10. THE LINUX KERNEL DOCUMENTATION. **ioctl based interfaces** e **Unreliable Guide To Locking**. Disponível em: <https://docs.kernel.org/>.
