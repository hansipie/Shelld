# Shelld Test Suite

Suite de tests pour valider le fonctionnement du daemon shelld.

## Structure

```
tests/
├── test_common.sh              # Fonctions utilitaires communes
├── test_api_commands.sh        # Tests des commandes API (CREATE, LIST, DESTROY, etc.)
├── test_simple_commands.sh     # Tests de commandes simples (pwd, ls, echo)
├── test_directory_change.sh    # Tests de persistance des changements de répertoire
├── test_long_commands.sh       # Tests des commandes asynchrones longues
├── run_all_tests.sh            # Script principal pour lancer tous les tests
└── README.md                   # Ce fichier
```

## Prérequis

1. **Compiler shelld** :
   ```bash
   cd ../src
   mkdir -p build && cd build
   cmake ..
   make
   ```

2. **Démarrer le daemon** :
   ```bash
   ./shelld
   # ou avec un chemin de socket personnalisé :
   ./shelld /tmp/custom.sock
   ```

3. **Installer netcat** (si pas déjà installé) :
   ```bash
   # Debian/Ubuntu
   sudo apt install netcat-openbsd

   # Fedora
   sudo dnf install nmap-ncat
   ```

## Utilisation

### Lancer tous les tests

```bash
cd tests
./run_all_tests.sh
```

### Lancer un test spécifique

```bash
# Test des commandes API
./test_api_commands.sh

# Test des commandes simples
./test_simple_commands.sh

# Test des changements de répertoire
./test_directory_change.sh

# Test des commandes longues (async)
./test_long_commands.sh
```

### Utiliser un socket personnalisé

```bash
export SHELLD_SOCKET=/tmp/custom.sock
./run_all_tests.sh
```

## Description des tests

### 1. test_api_commands.sh
Tests des commandes de l'API shelld :
- ✓ HELP : affichage de l'aide
- ✓ CREATE : création de session
- ✓ CREATE avec nom invalide
- ✓ LIST : liste des sessions
- ✓ CREATE en doublon (doit échouer)
- ✓ EXEC sur session inexistante (doit échouer)
- ✓ DESTROY : destruction de session

### 2. test_simple_commands.sh
Tests de commandes shell basiques :
- ✓ pwd : affichage du répertoire courant
- ✓ ls : listage de fichiers
- ✓ echo : affichage de texte
- ✓ Commandes avec pipe (|)
- ✓ Commandes chaînées avec &&

### 3. test_directory_change.sh
Tests de persistance du répertoire de travail :
- ✓ pwd initial
- ✓ cd /tmp et vérification avec pwd
- ✓ cd vers répertoire de test
- ✓ cd vers sous-répertoire
- ✓ cd avec chemin relatif (..)
- ✓ cd ~ (répertoire home)

### 4. test_long_commands.sh
Tests des commandes asynchrones longues :
- ✓ Démarrage d'un job async (EXEC_ASYNC)
- ✓ Vérification du statut (JOB_STATUS) - état RUNNING
- ✓ Récupération d'output partiel (JOB_OUTPUT partial)
- ✓ Attente de complétion et vérification du statut COMPLETED
- ✓ Récupération de l'output final
- ✓ Liste des jobs (JOB_LIST)
- ✓ Démarrage et annulation d'un job (JOB_CANCEL) - état CANCELLED
- ✓ Nettoyage d'un job terminé (JOB_CLEANUP)
- ✓ Job avec output incrémental (polling)
- ✓ Jobs concurrents multiples

## Format de sortie

Les tests utilisent un code couleur :
- 🟢 **Vert** : Test réussi
- 🔴 **Rouge** : Test échoué
- 🔵 **Bleu** : Informations

Chaque test affiche :
- Le nom du test
- Le résultat (✓ ou ✗)
- En cas d'échec : valeurs attendues vs obtenues

## Développement

### Ajouter un nouveau test

1. Créer un fichier `test_nom.sh`
2. Sourcer les utilitaires communs :
   ```bash
   source "$SCRIPT_DIR/test_common.sh"
   ```
3. Utiliser les fonctions d'assertion :
   - `assert_contains output expected test_name`
   - `assert_equals output expected test_name`
   - `assert_not_contains output unexpected test_name`
4. Appeler `print_summary` à la fin
5. Ajouter le test dans `run_all_tests.sh`

### Fonctions utilitaires disponibles

- `send_command "CMD"` : Envoie une commande au daemon
- `wait_for_socket` : Attend que le socket soit disponible
- `assert_contains` : Vérifie qu'une chaîne contient un pattern
- `assert_equals` : Vérifie l'égalité stricte
- `assert_not_contains` : Vérifie qu'une chaîne ne contient pas un pattern
- `generate_session_name` : Génère un nom de session unique
- `cleanup_session` : Détruit une session
- `create_test_dir` : Crée un répertoire de test temporaire
- `cleanup_test_dir` : Supprime un répertoire de test
- `print_summary` : Affiche le résumé des tests

## Debugging

Pour debug un test spécifique :

```bash
# Activer le mode verbose
bash -x ./test_api_commands.sh

# Voir les logs du daemon en temps réel
tail -f /tmp/shelld.log  # si le daemon log dans un fichier
```

## Notes

- Les tests créent des sessions avec des noms uniques (`test_session_$$_$RANDOM`)
- Les sessions sont automatiquement nettoyées après chaque test
- Les répertoires de test temporaires sont créés dans `/tmp/shelld_test_*`
- Timeout par défaut des commandes : 5 secondes
- Les tests async peuvent prendre plusieurs secondes à s'exécuter
