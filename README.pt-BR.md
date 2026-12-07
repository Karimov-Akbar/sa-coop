<p align="center">
  <img src="docs/images/logo.png" alt="SA:COOP" width="440">
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.ru.md">Русский</a> ·
  <b>Português (Brasil)</b>
</p>

# SA:COOP

SA:COOP é um mod para GTA San Andreas que permite jogar
a história em modo cooperativo pela rede, com 2 a 4 jogadores.

Um jogador atua como anfitrião: a partida utiliza seu mundo
e seus jogos salvos. Os demais jogadores participam da história
com seus próprios personagens, dinheiro, habilidades e aparência.

O projeto também possui uma versão para
[Android](https://github.com/Karimov-Akbar/sa-coop-android),
com suporte a partidas entre computadores e celulares.

[Site oficial](https://karimov-akbar.github.io/sa-coop-landing/)

![SA:COOP](docs/images/hero.jpg)

## Funcionalidades

### História cooperativa

Jogue as missões da história com seus amigos.
O anfitrião inicia as missões, enquanto os parceiros
recebem objetivos, marcadores, instruções e recompensas.

As missões aguardam os jogadores nos marcadores.
O anfitrião pode iniciar imediatamente pressionando Y.

Os jogadores podem participar das perseguições, combates,
corridas e outras atividades das missões.

### Cenas sincronizadas

As cenas são reproduzidas para todos os jogadores.
Os parceiros aparecem ao lado de CJ, utilizando
seus próprios personagens.

Para pular uma cena, os jogadores precisam concordar.

![Cenas cooperativas](docs/images/cutscenes.gif)

### Mundo compartilhado

Pedestres, veículos, clima, horário, polícia, territórios
de gangues, objetos e alterações do mapa são sincronizados.

Os jogadores podem explorar o mundo juntos ou separadamente.

### Veículos

Dirija seus próprios veículos ou viaje como passageiro.
Passageiros podem atirar pelas janelas dos veículos.

Danos, modificações, rádio e diversos componentes
dos veículos são sincronizados.

![Veículos](docs/images/drive-by.gif)

### Progresso individual

Cada jogador possui seu próprio dinheiro, aparência
e diversas habilidades.

Quando o anfitrião salva a partida, o progresso dos
parceiros também é armazenado pelo servidor.

O progresso da história acompanha o mundo do anfitrião.

### Fogo amigo e vida compartilhada

O anfitrião pode permitir que os jogadores causem
dano uns aos outros.

A opção Vida compartilhada faz com que a morte
de qualquer jogador provoque o fracasso da missão.

Essas opções estão disponíveis ao criar uma partida.

### Idiomas

O cliente oferece três idiomas:

- Russo (RU)
- Inglês (EN)
- Português brasileiro (PT-BR)

Cada jogador escolhe seu idioma individualmente
no cabeçalho do menu F9.

A interface, as instruções, as notificações e as mensagens
conhecidas do servidor possuem localização em português.

Mensagens personalizadas permanecem no idioma original.
A tradução não altera o protocolo multiplayer.

### Animações

Pressione U para abrir o menu de animações.

O mod oferece emoções, poses, ações, danças,
animações em dupla e pacotes adicionais.

Animações personalizadas podem ser adicionadas
à pasta `coop/anims` no formato `.ifp`.

Outros jogadores precisam dos mesmos arquivos
para visualizar animações personalizadas.

![Animações](docs/images/animations.gif)

### Skins

Pressione F4 para selecionar outro personagem.

O menu oferece personagens originais do jogo,
pacotes adicionais e skins personalizadas.

Para adicionar uma skin própria, coloque arquivos
`.dff` e `.txd` com o mesmo nome em `coop/skins`.

A opção Voltar ao CJ restaura o personagem original.

![Skins](docs/images/skins.gif)

### Atividades cooperativas

Os jogadores podem participar de trabalhos de táxi,
paramédico, bombeiro, vigilante, entregas, corridas,
atividades da pedreira e outras atividades.

Também existem competições de basquete, sinuca,
dança, cassino, corridas e triatlo.

Pressione Y para convidar parceiros a uma atividade
compatível, ou U para iniciar um desafio quando disponível.

### Comunicação

O mod possui chat de texto e voz.

O menu F2 permite consultar os jogadores,
transferir dinheiro e entregar armas.

Também existem solicitações de teletransporte,
marcadores compartilhados e cores individuais.

## Instalação

É necessário possuir GTA San Andreas para PC,
versão 1.0 US.

1. Extraia o pacote completo do SA:COOP na pasta do jogo.
2. Confirme que `coop.asi`, os instaladores e a pasta `coop`
   estão ao lado de `gta_sa.exe`.
3. Execute `install-pt-br.bat`.
4. Inicie o jogo e selecione PT-BR no menu F9.
5. Informe seu apelido.

Se o jogo já possuir um ASI Loader compatível,
o instalador preservará a instalação existente.

Não coloque o próprio SA:COOP na pasta modloader.

O pacote inclui `LEIA-ME.pt-BR.txt`, um guia rápido
de instalação e utilização.

## Como jogar

### Criar partida

1. Pressione F9.
2. Selecione Criar partida.
3. Escolha um jogo salvo ou Novo jogo.
4. Configure a quantidade de jogadores, de 2 a 4.
5. Clique em Iniciar servidor.
6. Copie o código de convite e envie aos seus amigos.

Compartilhe o código apenas com pessoas com quem
pretende jogar, pois ele contém informações de conexão.

### Entrar em uma partida

1. Pressione F9.
2. Selecione Entrar.
3. Informe seu apelido.
4. Cole o código de convite recebido.
5. Clique em Conectar.

Na mesma rede local, é possível utilizar o endereço IP
e a porta informados pelo anfitrião.

O anfitrião joga o prólogo sozinho quando inicia
um novo jogo. Os parceiros aparecem quando CJ
sobe na bicicleta.

### Problemas de conexão

O mod utiliza UPnP e técnicas de travessia de NAT.

Quando a conexão direta não funciona, o anfitrião
pode configurar um serviço de retransmissão na
opção `turn` de `coop/server.ini`.

A porta padrão do servidor é UDP 7788.

Consulte o firewall e verifique se o servidor está ativo.
Não desative indiscriminadamente as proteções do sistema.

### Jogos salvos

Preserve os jogos salvos e os dados em `coop/server-data`.

Em instalações dentro de Program Files, os dados podem
estar em `%LOCALAPPDATA%/SA-COOP/server-data`.

O perfil de cada parceiro é associado ao seu apelido.
Alterá-lo pode fazer com que o servidor utilize outro perfil.

## Controles

| Tecla | Função |
|---|---|
| F9 | Menu SA:COOP |
| F2 | Jogadores, dinheiro e armas |
| F4 | Skins |
| F7 | Ocultar ou restaurar a interface |
| T | Chat |
| B | Chat de voz |
| G | Entrar como passageiro |
| U | Animações |
| Y / N | Aceitar ou recusar |
| Enter / Esc | Solicitar ou recusar o avanço de cenas |

As teclas principais podem ser alteradas no menu
Controles, disponível no F9.

## Comandos

| Comando | Função |
|---|---|
| /help | Exibir ajuda |
| /players | Listar jogadores |
| /pm | Enviar mensagem privada |
| /me | Exibir uma ação |
| /tp | Solicitar teletransporte até um parceiro |
| /tphere | Solicitar que um parceiro venha até você |
| /anims | Abrir o menu de animações |
| /anims ID | Reproduzir uma animação |
| /blip | Alterar a cor do marcador |
| /kick | Expulsar jogador, disponível ao anfitrião |
| /say | Enviar mensagem do servidor |

Com mais de dois jogadores, informe o número do
destinatário em `/tp` e `/tphere`.

## Configuração do idioma

O idioma pode ser selecionado no F9 ou configurado
manualmente no arquivo `coop/coop.ini`:

~~~ini
[player]
language = pt-BR
~~~

Os valores disponíveis são `ru`, `en` e `pt-BR`.

## Limitações

- Apenas GTA San Andreas 1.0 US é suportado.
- As missões da história são conduzidas pelo anfitrião.
- Certas atividades e competições são limitadas a dois jogadores.
- Mods que alteram a história precisam ser compatíveis entre os jogadores.
- Arquivos `data/script/main.scm` diferentes podem impedir o carregamento do mundo.
- Alguns elementos de lojas e atividades são individuais.
- Cada jogador escuta suas próprias músicas personalizadas.
- Certas redes podem exigir um serviço de retransmissão.

Consulte o [README original](README.md#limitations)
para a lista detalhada de limitações.

## Compilação a partir do código-fonte

O projeto original utiliza Python 3.10 ou superior
e o compilador LLVM-MinGW para Windows x86.

No Windows:

~~~powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
python tools/build.py
python tools/build.py dist
python tools/fsd_check.py
python tools/i18n_check.py
~~~

O pacote final será gerado em `dist/SA-COOP.zip`.

## Estrutura do projeto

| Diretório | Componente |
|---|---|
| src/client | Cliente do jogo, coop.asi |
| src/server | Servidor multiplayer |
| src/loader | ASI Loader |
| src/common | Protocolo e código compartilhado |
| package | Arquivos incluídos na distribuição |
| tools | Ferramentas de compilação e validação |

## Reportar problemas

Utilize as [Issues do projeto original](../../issues)
para reportar erros e sugerir melhorias.

Inclua a versão do mod e uma descrição de como
reproduzir o problema.

Quando necessário, anexe:

- `coop/coop.log`
- `coop/crash.log`
- `coop/server-data/server.log`

Não publique senhas, códigos de convite ou dados pessoais.

## Créditos e dependências

O SA:COOP utiliza ENet, MinHook, Font Awesome,
LLVM-MinGW e contribuições de diversos autores
de animações e skins.

Os créditos completos e links para os projetos
originais estão na seção
[Third-party code](README.md#third-party-code).

## Licença

O código do SA:COOP é distribuído sob a
[licença MIT](LICENSE).

As dependências possuem suas próprias licenças.

SA:COOP não possui vínculo com a Rockstar Games
ou Take-Two Interactive.

É necessário possuir sua própria cópia do GTA San Andreas.
