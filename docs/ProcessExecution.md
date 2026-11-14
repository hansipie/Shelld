# Rapport : Approches d'exécution de processus pour Shelld

## Introduction

Ce document analyse les trois principales approches pour exécuter des commandes shell dans un daemon comme Shelld :
1. **popen** (approche actuellement utilisée)
2. **fork/exec**
3. **PTY (Pseudo-Terminal)**

Chaque approche présente des compromis différents en termes de complexité, fonctionnalités et cas d'usage.

---

## 1. popen (Approche actuelle)

### Description
`popen()` est une fonction de haut niveau qui crée un processus enfant et établit un pipe unidirectionnel entre le processus parent et le shell enfant.

### Forces ✓

- **Simplicité d'implémentation** : API minimale avec une seule fonction
- **Gestion automatique** : Le shell enfant est géré automatiquement
- **Capture facile de stdout** : La sortie est directement disponible via le FILE* retourné
- **Moins de code** : Réduit significativement la complexité du code
- **Exécution via shell** : Supporte nativement les redirections, pipes et wildcards (`ls *.txt | grep foo`)
- **Portable** : Fonctionne sur tous les systèmes POSIX

### Faiblesses ✗

- **Pas de contrôle sur stderr** : Impossible de capturer stderr séparément de stdout sans redirection shell
- **Communication unidirectionnelle** : Soit lecture (`"r"`), soit écriture (`"w"`), pas les deux
- **Pas d'interaction bidirectionnelle** : Impossible d'envoyer des données à stdin pendant l'exécution
- **Programmes interactifs non supportés** : vim, less, top, nano échoueront ou se comporteront mal
- **Pas de TTY** : Les programmes qui vérifient `isatty()` détecteront qu'ils ne sont pas dans un terminal
- **Bufferisation** : La sortie peut être bufferisée de manière imprévisible
- **Pas de job control** : Impossible d'envoyer des signaux comme Ctrl+C de manière interactive
- **Pas de support des couleurs ANSI** : Les programmes ne généreront pas de sorties colorées
- **Pas de contrôle fin de l'environnement** : Hérite de l'environnement du shell intermédiaire
- **Sécurité** : Injection de commandes shell possible si les entrées ne sont pas sanitizées
- **Pas de détection de changement de répertoire** : Le `cd` s'exécute dans un sous-shell et n'affecte pas les commandes suivantes

### Cas d'usage idéaux
- Scripts simples et commandes non-interactives
- Prototype rapide
- Commandes shell complexes avec pipes et redirections
- Quand TTY n'est pas nécessaire

---

## 2. fork/exec

### Description
`fork()` crée une copie du processus, puis `exec()` remplace le code du processus enfant par le nouveau programme. Cette approche nécessite la gestion manuelle des pipes pour l'I/O.

### Forces ✓

- **Contrôle total du processus** : Contrôle précis sur le cycle de vie du processus enfant
- **Gestion séparée des flux** : stdin, stdout, stderr peuvent être gérés indépendamment
- **Pas de shell intermédiaire** : Plus sécurisé (pas d'injection shell avec `execvp`)
- **Contrôle de l'environnement** : Modification fine des variables d'environnement via `execve`
- **Gestion des signaux** : Contrôle précis sur les signaux envoyés au processus
- **Communication bidirectionnelle** : Possibilité de créer plusieurs pipes pour lire et écrire
- **Performance** : Pas de surcharge liée au lancement d'un shell intermédiaire
- **Sécurité renforcée** : Pas d'interprétation shell des arguments

### Faiblesses ✗

- **Complexité d'implémentation** : Nécessite beaucoup plus de code (création de pipes, gestion des descripteurs)
- **Gestion manuelle des erreurs** : Doit gérer les échecs de fork, exec, pipe, dup2 séparément
- **Pas de support shell natif** : Les pipes, redirections et wildcards doivent être gérés manuellement
- **Pas de TTY** : Comme popen, pas de support pour les programmes interactifs
- **Gestion du working directory** : Doit utiliser `chdir()` dans le processus enfant
- **Fermeture de descripteurs** : Doit fermer explicitement les bons descripteurs dans parent et enfant
- **Race conditions possibles** : Entre fork et exec, le processus enfant est dans un état intermédiaire
- **Pas de détection isatty()** : Les programmes qui vérifient s'ils sont dans un terminal échoueront

### Cas d'usage idéaux
- Besoin de contrôle précis sur l'exécution
- Sécurité critique (éviter l'injection shell)
- Gestion séparée de stdout/stderr
- Quand les features shell ne sont pas nécessaires
- Programmes avec communication stdin/stdout complexe

---

## 3. PTY (Pseudo-Terminal)

### Description
Un PTY émule un terminal virtuel, permettant aux programmes de s'exécuter comme s'ils étaient dans un vrai terminal. Utilise `openpty()` ou `/dev/ptmx` pour créer une paire master/slave.

### Forces ✓

- **Émulation complète de terminal** : Les programmes se comportent exactement comme dans un vrai shell
- **Support des programmes interactifs** : vim, less, top, htop, nano fonctionnent correctement
- **Job control** : Support de Ctrl+C, Ctrl+Z, foreground/background
- **Détection TTY** : `isatty()` retourne true, les programmes adaptent leur comportement
- **Couleurs ANSI** : Les programmes génèrent des sorties colorées
- **Taille de terminal** : Gestion de SIGWINCH et dimensions du terminal
- **Comportement shell authentique** : Les programmes se comportent comme attendu par l'utilisateur
- **Line editing** : Historique de commandes, édition de ligne fonctionnent
- **Gestion des processus groupes** : Support correct des jobs et session IDs
- **Persistence de session** : Peut implémenter un équivalent de screen/tmux

### Faiblesses ✗

- **Complexité maximale** : Implémentation la plus complexe des trois approches
- **Gestion termios** : Nécessite configuration des attributs du terminal (`tcgetattr`, `tcsetattr`)
- **Parsing de séquences d'échappement** : Si besoin de filtrer/interpréter les codes ANSI (resolved in Shelld with libghostty-vt, see [Update](#update-terminal-emulation-with-libghostty-vt))
- **Gestion des signaux complexe** : SIGWINCH, SIGHUP, SIGCHLD doivent être gérés
- **Bufferisation imprévisible** : Le buffering du PTY peut causer des problèmes de timing
- **Portabilité** : Différences entre systèmes (BSD vs Linux) pour la création de PTY
- **Ressources système** : Chaque PTY consomme des ressources kernel limitées
- **Debugging difficile** : Le comportement peut différer selon les environnements
- **Problèmes de détachement** : Gestion du SIGHUP quand le master se ferme
- **Code volumineux** : Nécessite plusieurs centaines de lignes de code pour une implémentation robuste

### Cas d'usage idéaux
- Daemon de shell persistant (comme shpool, tmux, screen)
- Support obligatoire des programmes interactifs
- Émulation complète d'un terminal
- Quand l'expérience utilisateur doit être identique à un shell natif

---

## Comparaison directe

| Critère | popen | fork/exec | PTY |
|---------|-------|-----------|-----|
| **Complexité** | ★☆☆☆☆ | ★★★☆☆ | ★★★★★ |
| **Contrôle** | ★☆☆☆☆ | ★★★★☆ | ★★★★★ |
| **Performance** | ★★★☆☆ | ★★★★★ | ★★★☆☆ |
| **Sécurité** | ★★☆☆☆ | ★★★★★ | ★★★★☆ |
| **Programmes interactifs** | ✗ | ✗ | ✓ |
| **Job control** | ✗ | ✗ | ✓ |
| **Gestion stderr** | ✗ | ✓ | ✓ |
| **Communication bidirectionnelle** | ✗ | ✓ | ✓ |
| **Support TTY** | ✗ | ✗ | ✓ |
| **Lignes de code (approx.)** | 50 | 150-200 | 300-500 |

---

## Problèmes spécifiques à Shelld avec popen

### 1. Persistence de l'état shell
**Problème** : Chaque `popen()` lance un nouveau shell, donc :
- `cd /tmp` dans une commande n'affecte pas la suivante
- `export VAR=value` est perdu après la commande
- L'historique n'est pas partagé

**Solution actuelle** : Suivi manuel du working directory et des variables d'environnement.

**Solution avec PTY** : Un vrai shell bash persiste entre les commandes.

### 2. Programmes interactifs
**Problème** : Des outils courants échouent :
```bash
# Ces commandes ne fonctionneront pas correctement
vim file.txt          # Erreur "Vim: Warning: Output is not to a terminal"
less output.log       # Affichage cassé
htop                  # Erreur "Error opening terminal"
python (interactif)   # Pas de prompt
```

### 3. Ctrl+C et signaux
**Problème** : Impossible d'interrompre une commande longue de manière interactive.
- `sleep 1000` ne peut pas être interrompu par le client
- Nécessite de tuer brutalement le processus

### 4. Couleurs et formatage
**Problème** : Les commandes comme `ls --color=auto` ne produisent pas de couleurs car elles détectent qu'elles ne sont pas dans un TTY.

### 5. Prompt shell
**Problème** : Pas de prompt visible pour l'utilisateur, pas d'indication du répertoire courant ou de l'état.

---

## Recommandations pour Shelld

### Court terme (MVP)
**Garder popen** pour :
- Valider l'architecture du daemon
- Tester l'API et les commandes de base
- Prototyper rapidement

**Ajouter** :
- Sanitization des entrées pour éviter l'injection shell
- Meilleure gestion des erreurs
- Timeout sur les commandes

### Moyen terme (Production)
**Migrer vers PTY** car Shelld nécessite :
- ✓ Persistence de sessions shell (objectif principal)
- ✓ Support des outils interactifs
- ✓ Comportement identique à un shell natif
- ✓ Job control pour Ctrl+C

**Implémentation suggérée** :
1. Créer une classe `PTYSession` encapsulant la gestion du PTY
2. Fork + setsid() pour créer une nouvelle session
3. Attacher un bash persistent au PTY slave
4. Le master lit/écrit via le daemon

### Référence : shpool
Le projet shpool (Rust) utilise des PTY et est le plus proche de vos objectifs. Code de référence :
- https://github.com/shell-pool/shpool/blob/main/libshpool/src/pty.rs

---

## Exemple d'implémentation PTY (pseudo-code C++)

```cpp
class PTYSession {
    int master_fd;
    pid_t shell_pid;

    void create() {
        int slave_fd;
        openpty(&master_fd, &slave_fd, nullptr, nullptr, nullptr);

        shell_pid = fork();
        if (shell_pid == 0) {
            // Child process
            setsid();  // Create new session
            ioctl(slave_fd, TIOCSCTTY, 0);  // Make controlling terminal

            dup2(slave_fd, 0);  // stdin
            dup2(slave_fd, 1);  // stdout
            dup2(slave_fd, 2);  // stderr
            close(master_fd);

            execl("/bin/bash", "bash", "-i", nullptr);
            exit(1);
        }
        close(slave_fd);
    }

    void write_command(const std::string& cmd) {
        write(master_fd, cmd.c_str(), cmd.size());
        write(master_fd, "\n", 1);
    }

    std::string read_output() {
        char buffer[4096];
        ssize_t n = read(master_fd, buffer, sizeof(buffer));
        return std::string(buffer, n);
    }
};
```

---

## Conclusion

| Approche | Verdict | Justification |
|----------|---------|---------------|
| **popen** | ✓ MVP uniquement | Suffisant pour prototyper, mais trop limité pour production |
| **fork/exec** | ~ Alternative | Bon pour sécurité, mais ne résout pas les problèmes de TTY |
| **PTY** | ✓✓ Recommandé | Seule solution pour un daemon de shell avec persistence réelle |

**Pour Shelld, la migration vers PTY est fortement recommandée** car elle seule permet de réaliser pleinement l'objectif d'un daemon de shell persistent avec support des programmes interactifs.

La complexité accrue est justifiée par les fonctionnalités essentielles qu'elle apporte et l'alignement avec les projets de référence (shpool, tmux).

---

## Update: Terminal Emulation with libghostty-vt

The PTY migration recommended above is done (`PTYSession`). It left one
weakness from the list: a PTY produces terminal output (escape sequences,
`\r` progress bars, full-screen redraws), and Shelld first handled it by
stripping ANSI codes with a regex. That garbled any output that rewrites the
screen and gave no view of programs like `top` or `vim`.

Shelld now feeds the PTY output to [libghostty-vt](https://lib.ghostty.org/vt/),
the terminal emulation library of Ghostty:

| Problem with raw PTY output | How libghostty-vt solves it |
|-----------------------------|-----------------------------|
| Escape sequences and `\r` overwrites | Output is rendered by an emulator, then formatted as plain text |
| Full-screen programs unreadable | `SCREEN` shows the current screen |
| Command boundaries detected from echoed text | Private OSC markers reported by a callback |
| Working directory parsed from text | OSC 7, tracked by the emulator |
| No exit code | OSC 133;D semantic prompt |
| Terminal queries unanswered | Replies written back to the PTY |

This completes the PTY approach: the PTY gives programs a real terminal, and
the emulator gives Shelld a real view of that terminal.

Details: [TerminalEmulation.md](TerminalEmulation.md).

---

## Ressources

- `man 3 popen`
- `man 2 fork` / `man 3 exec`
- `man 7 pty` / `man 3 openpty`
- Advanced Programming in the UNIX Environment (Stevens) - Chapitre 19 (PTY)
- https://github.com/shell-pool/shpool (implémentation de référence)
- https://lib.ghostty.org/vt/ (libghostty-vt, terminal emulation)
