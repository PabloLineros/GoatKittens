/*
 * EXPLODING KITTENS - Servidor TCP
 * Arquitectura: Servidor concurrente con fork() por cliente
 * Protocolo: TIPO|JUGADOR|DATOS\n (inspirado en el certamen)
 *
 * Compilar: gcc -o server server.c -lpthread
 * Ejecutar: ./server 8080
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/wait.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>


/* ============================
   CONSTANTES Y TIPOS DE CARTAS
   ============================ */

#define PORT_DEFAULT    8080
#define MAX_PLAYERS     6
#define MAX_HAND        20
#define MAX_DECK        60
#define MAX_MSG         512
#define MAX_NAME        32
#define BACKLOG         10

/* Tipos de carta */
typedef enum {
    CARD_EXPLODING_KITTEN = 0,
    CARD_DEFUSE,
    CARD_NOPE,
    CARD_SKIP,
    CARD_ATTACK,
    CARD_SHUFFLE,
    CARD_SEE_THE_FUTURE,
    CARD_FAVOR,
    CARD_CAT_TACO,      /* Cartas de gato (pares) */
    CARD_CAT_POTATO,
    CARD_CAT_WATERMELON,
    CARD_COUNT
} CardType;

/* CPU forward declarations */
int cpu_choose_insert_pos(void);
int cpu_should_nope(CardType card);


const char *CARD_NAMES[] = {
    "EXPLODING_KITTEN",
    "DEFUSE",
    "NOPE",
    "SKIP",
    "ATTACK",
    "SHUFFLE",
    "SEE_THE_FUTURE",
    "FAVOR",
    "CAT_TACO",
    "CAT_POTATO",
    "CAT_WATERMELON"
};

/* Tipos de mensaje del protocolo */
#define MSG_JOIN        "JOIN"       /* cliente -> servidor: unirse */
#define MSG_READY       "READY"      /* cliente -> servidor: listo */
#define MSG_PLAY        "PLAY"       /* cliente -> servidor: jugar carta */
#define MSG_DRAW        "DRAW"       /* cliente -> servidor: robar carta */
#define MSG_INSERT      "INSERT"     /* cliente -> servidor: insertar EK en mazo */
#define MSG_FAVOR_GIVE  "FAVOR_GIVE" /* cliente -> servidor: dar carta por favor */
#define MSG_NOPE        "NOPE"       /* cliente -> servidor: nopear acción */

#define MSG_WELCOME     "WELCOME"    /* servidor -> cliente */
#define MSG_GAME_START  "GAME_START" /* servidor -> cliente */
#define MSG_HAND        "HAND"       /* servidor -> cliente: mano del jugador */
#define MSG_TURN        "TURN"       /* servidor -> cliente: de quién es el turno */
#define MSG_CARD_PLAYED "CARD_PLAYED"/* servidor -> cliente: carta jugada */
#define MSG_DREW_CARD   "DREW_CARD"  /* servidor -> cliente: carta robada */
#define MSG_FUTURE      "FUTURE"     /* servidor -> cliente: ver el futuro */
#define MSG_EXPLODED    "EXPLODED"   /* servidor -> cliente: jugador explotó */
#define MSG_DEFUSED     "DEFUSED"    /* servidor -> cliente: kitten defused */
#define MSG_INSERT_POS  "INSERT_POS" /* servidor -> cliente: pedir posición inserción */
#define MSG_FAVOR_REQ   "FAVOR_REQ"  /* servidor -> cliente: pedir carta por favor */
#define MSG_NOPE_WINDOW "NOPE_WIN"   /* servidor -> cliente: ventana para nopear */
#define MSG_NOPED       "NOPED"      /* servidor -> cliente: acción fue nopeada */
#define MSG_WINNER      "WINNER"     /* servidor -> cliente */
#define MSG_ERROR       "ERROR"      /* servidor -> cliente */
#define MSG_STATE       "STATE"      /* servidor -> cliente: estado del juego */

/* ============================
   ESTRUCTURAS DE DATOS
   ============================ */

typedef struct {
    CardType cards[MAX_HAND];
    int count;
} Hand;

typedef struct {
    CardType cards[MAX_DECK];
    int top;  /* índice de la carta en el tope */
} Deck;

typedef struct {
    int fd;                     /* socket del cliente (-1 si es CPU) */
    char name[MAX_NAME];
    Hand hand;
    int alive;                  /* 1 = vivo, 0 = explotó */
    int connected;
    int is_cpu;                 /* 1 = agente CPU */
} Player;

typedef struct {
    Player players[MAX_PLAYERS];
    int player_count;
    int started;
    int current_turn;           /* índice del jugador en turno */
    int attacks_pending;        /* cartas ATTACK acumuladas */
    Deck deck;
    Deck discard;
    pthread_mutex_t lock;
    int nope_window;            /* 1 = hay ventana de nope activa */
    CardType nope_target_card;
    int nope_target_player;
    int nope_count;             /* número de nopes jugados (impar=nopeado) */
    int alive_count;
    int ready_count;            /* jugadores humanos que pusieron READY */
    int cpu_mode;               /* 1 = modo 1v1 CPU, solo acepta 1 humano */
    /* CPU agent signaling */
    pthread_cond_t  cpu_cond;   /* señal para despertar al agente */
    int             cpu_idx;    /* índice del jugador CPU (-1 si no hay) */
    int             cpu_saw_ek; /* 1 = CPU vio EK en tope (via SEE_THE_FUTURE) */
    int             cpu_ek_pos; /* posición aproximada del EK conocida */
} GameState;



/* Estado global del juego (compartido entre threads) */
GameState game;


/* ============================
   UTILIDADES DE MAZO
   ============================ */

void deck_init(Deck *d) {
    d->top = -1;
}

void deck_push(Deck *d, CardType c) {
    if (d->top < MAX_DECK - 1) {
        d->top++;
        d->cards[d->top] = c;
    }
}

CardType deck_pop(Deck *d) {
    if (d->top < 0) return -1;
    return d->cards[d->top--];
}

CardType deck_peek(Deck *d, int offset) {
    /* offset 0 = tope, 1 = siguiente, 2 = siguiente siguiente */
    if (d->top - offset < 0) return -1;
    return d->cards[d->top - offset];
}

void deck_insert(Deck *d, CardType c, int pos) {
    /* pos 0 = tope, pos top+1 = fondo */
    if (d->top >= MAX_DECK - 1) return;
    /* desplazar cartas desde pos hacia abajo */
    int insert_at = d->top + 1 - pos;
    if (insert_at < 0) insert_at = 0;
    for (int i = d->top; i >= insert_at; i--) {
        d->cards[i + 1] = d->cards[i];
    }
    d->cards[insert_at] = c;
    d->top++;
}

void deck_shuffle(Deck *d) {
    for (int i = d->top; i > 0; i--) {
        int j = rand() % (i + 1);
        CardType tmp = d->cards[i];
        d->cards[i] = d->cards[j];
        d->cards[j] = tmp;
    }
}

/* ============================
   UTILIDADES DE MANO
   ============================ */

void hand_add(Hand *h, CardType c) {
    if (h->count < MAX_HAND) {
        h->cards[h->count++] = c;
    }
}

int hand_remove(Hand *h, CardType c) {
    for (int i = 0; i < h->count; i++) {
        if (h->cards[i] == c) {
            h->cards[i] = h->cards[--h->count];
            return 1;
        }
    }
    return 0;
}

int hand_has(Hand *h, CardType c) {
    for (int i = 0; i < h->count; i++) {
        if (h->cards[i] == c) return 1;
    }
    return 0;
}

/* ============================
   COMUNICACIÓN CON CLIENTES
   ============================ */

void send_msg(int fd, const char *type, const char *player, const char *data) {
    if (fd < 0) return; /* CPU player: no socket */
    char buf[MAX_MSG];
    snprintf(buf, sizeof(buf), "%s|%s|%s\n", type, player ? player : "", data ? data : "");
    send(fd, buf, strlen(buf), 0);
}

void broadcast(const char *type, const char *player, const char *data) {
    for (int i = 0; i < game.player_count; i++) {
        if (game.players[i].connected && game.players[i].fd > 0) {
            send_msg(game.players[i].fd, type, player, data);
        }
    }
}

void send_hand(int player_idx) {
    Player *p = &game.players[player_idx];
    char buf[MAX_MSG] = "";
    for (int i = 0; i < p->hand.count; i++) {
        if (i > 0) strcat(buf, ",");
        strcat(buf, CARD_NAMES[p->hand.cards[i]]);
    }
    send_msg(p->fd, MSG_HAND, p->name, buf);
}

void send_state(int player_idx) {
    /* Envía estado público: jugadores vivos, cartas en mazo, turno actual */
    char buf[MAX_MSG];
    char alive_list[256] = "";
    for (int i = 0; i < game.player_count; i++) {
        if (game.players[i].alive) {
            if (strlen(alive_list) > 0) strcat(alive_list, ",");
            strcat(alive_list, game.players[i].name);
        }
    }
    snprintf(buf, sizeof(buf), "deck=%d,turn=%s,alive=%s,attacks=%d",
             game.deck.top + 1,
             game.players[game.current_turn].name,
             alive_list,
             game.attacks_pending);
    send_msg(game.players[player_idx].fd, MSG_STATE, "", buf);
}

void broadcast_state() {
    for (int i = 0; i < game.player_count; i++) {
        if (game.players[i].connected) send_state(i);
    }
}

/* ============================
   LÓGICA DE INICIO DE JUEGO
   ============================ */

void build_deck() {
    deck_init(&game.deck);
    deck_init(&game.discard);

    /* Cartas base (sin EK ni Defuse por ahora) */
    for (int i = 0; i < 5; i++) deck_push(&game.deck, CARD_NOPE);
    for (int i = 0; i < 4; i++) deck_push(&game.deck, CARD_SKIP);
    for (int i = 0; i < 4; i++) deck_push(&game.deck, CARD_ATTACK);
    for (int i = 0; i < 4; i++) deck_push(&game.deck, CARD_SHUFFLE);
    for (int i = 0; i < 5; i++) deck_push(&game.deck, CARD_SEE_THE_FUTURE);
    for (int i = 0; i < 4; i++) deck_push(&game.deck, CARD_FAVOR);
    for (int i = 0; i < 4; i++) deck_push(&game.deck, CARD_CAT_TACO);
    for (int i = 0; i < 4; i++) deck_push(&game.deck, CARD_CAT_POTATO);
    for (int i = 0; i < 4; i++) deck_push(&game.deck, CARD_CAT_WATERMELON);

    deck_shuffle(&game.deck);

    /* Repartir 7 cartas a cada jugador + 1 DEFUSE */
    for (int i = 0; i < game.player_count; i++) {
        hand_add(&game.players[i].hand, CARD_DEFUSE);
        for (int j = 0; j < 7; j++) {
            hand_add(&game.players[i].hand, deck_pop(&game.deck));
        }
    }

    /* Insertar Exploding Kittens (player_count - 1) */
    for (int i = 0; i < game.player_count - 1; i++) {
        deck_push(&game.deck, CARD_EXPLODING_KITTEN);
    }
    /* Un DEFUSE extra al mazo */
    deck_push(&game.deck, CARD_DEFUSE);

    deck_shuffle(&game.deck);
}

void start_game() {
    srand(time(NULL));
    build_deck();
    game.started = 1;
    game.current_turn = 0;
    game.attacks_pending = 0;
    game.alive_count = game.player_count;

    broadcast(MSG_GAME_START, "", "");

    /* Enviar mano a cada jugador */
    for (int i = 0; i < game.player_count; i++) {
        game.players[i].alive = 1;
        send_hand(i);
    }

    broadcast_state();

    /* Anunciar primer turno */
    broadcast(MSG_TURN, game.players[game.current_turn].name, "");
    /* Despertar CPU si empieza primero */
    if (game.cpu_idx >= 0 && game.current_turn == game.cpu_idx) {
        pthread_cond_signal(&game.cpu_cond);
    }
}

/* ============================
   LÓGICA DE TURNOS
   ============================ */

int next_alive(int from) {
    int idx = (from + 1) % game.player_count;
    while (!game.players[idx].alive) {
        idx = (idx + 1) % game.player_count;
    }
    return idx;
}

void advance_turn() {
    if (game.attacks_pending > 0) {
        game.attacks_pending--;
        if (game.attacks_pending == 0) {
            game.current_turn = next_alive(game.current_turn);
        }
    } else {
        game.current_turn = next_alive(game.current_turn);
    }
    broadcast(MSG_TURN, game.players[game.current_turn].name, "");
    broadcast_state();
    /* Despertar al agente CPU si es su turno */
    if (game.cpu_idx >= 0 && game.current_turn == game.cpu_idx) {
        pthread_cond_signal(&game.cpu_cond);
    }
}

/* ============================
   EFECTOS DE CARTAS
   ============================ */

void effect_skip(int player_idx) {
    char buf[64];
    snprintf(buf, sizeof(buf), "player=%s", game.players[player_idx].name);
    broadcast(MSG_CARD_PLAYED, game.players[player_idx].name, "SKIP");
    advance_turn();
}

void effect_attack(int player_idx) {
    broadcast(MSG_CARD_PLAYED, game.players[player_idx].name, "ATTACK");
    /* El siguiente jugador debe robar 2 veces (o acumular) */
    game.attacks_pending += 2;
    advance_turn();
}

void effect_shuffle(int player_idx) {
    broadcast(MSG_CARD_PLAYED, game.players[player_idx].name, "SHUFFLE");
    deck_shuffle(&game.deck);
    broadcast_state();
}

void effect_see_the_future(int player_idx) {
    broadcast(MSG_CARD_PLAYED, game.players[player_idx].name, "SEE_THE_FUTURE");
    /* Enviar las 3 cartas del tope solo al jugador */
    char buf[128];
    snprintf(buf, sizeof(buf), "%s,%s,%s",
             game.deck.top >= 0 ? CARD_NAMES[deck_peek(&game.deck, 0)] : "NONE",
             game.deck.top >= 1 ? CARD_NAMES[deck_peek(&game.deck, 1)] : "NONE",
             game.deck.top >= 2 ? CARD_NAMES[deck_peek(&game.deck, 2)] : "NONE");
    send_msg(game.players[player_idx].fd, MSG_FUTURE, game.players[player_idx].name, buf);
}

void effect_favor(int player_idx, int target_idx) {
    broadcast(MSG_CARD_PLAYED, game.players[player_idx].name, "FAVOR");
    /* Pedir al target que elija una carta para dar */
    char buf[64];
    snprintf(buf, sizeof(buf), "from=%s,to=%s",
             game.players[target_idx].name, game.players[player_idx].name);
    send_msg(game.players[target_idx].fd, MSG_FAVOR_REQ, game.players[player_idx].name, buf);
    send_hand(target_idx);
}

/* ============================
   PROCESAMIENTO DE ROBAR CARTA
   ============================ */

void process_draw(int player_idx) {
    if (game.deck.top < 0) {
        send_msg(game.players[player_idx].fd, MSG_ERROR, "", "deck_empty");
        return;
    }

    CardType drawn = deck_pop(&game.deck);

    if (drawn == CARD_EXPLODING_KITTEN) {
        /* ¿Tiene defuse? */
        if (hand_has(&game.players[player_idx].hand, CARD_DEFUSE)) {
            hand_remove(&game.players[player_idx].hand, CARD_DEFUSE);
            deck_push(&game.discard, CARD_DEFUSE);
            broadcast(MSG_DEFUSED, game.players[player_idx].name, "");
            if (game.players[player_idx].is_cpu) {
                /* CPU elige posición automáticamente */
                int pos = cpu_choose_insert_pos();
                deck_insert(&game.deck, CARD_EXPLODING_KITTEN, pos);
                printf("[CPU] Auto-insertó EK en posición %d\n", pos);
                broadcast_state();
                advance_turn();
            } else {
                /* Pedir al jugador humano dónde insertar el EK */
                char buf[64];
                snprintf(buf, sizeof(buf), "deck_size=%d", game.deck.top + 1);
                send_msg(game.players[player_idx].fd, MSG_INSERT_POS,
                         game.players[player_idx].name, buf);
                send_hand(player_idx);
            }
            /* El turno NO avanza hasta que el jugador inserte el EK (humano) */
        } else {
            /* ¡EXPLOTA! */
            game.players[player_idx].alive = 0;
            game.alive_count--;
            broadcast(MSG_EXPLODED, game.players[player_idx].name, "");

            if (game.alive_count == 1) {
                /* Buscar ganador */
                for (int i = 0; i < game.player_count; i++) {
                    if (game.players[i].alive) {
                        broadcast(MSG_WINNER, game.players[i].name, "");
                        break;
                    }
                }
            } else {
                advance_turn();
            }
        }
    } else {
        hand_add(&game.players[player_idx].hand, drawn);
        char buf[64];
        snprintf(buf, sizeof(buf), "card=%s", CARD_NAMES[drawn]);
        send_msg(game.players[player_idx].fd, MSG_DREW_CARD,
                 game.players[player_idx].name, buf);
        /* Broadcast genérico (sin revelar carta) */
        broadcast(MSG_DREW_CARD, game.players[player_idx].name, "card=HIDDEN");
        send_hand(player_idx);
        broadcast_state();

        if (game.attacks_pending > 0) {
            /* Debe seguir robando */
            game.attacks_pending--;
            if (game.attacks_pending == 0) {
                advance_turn();
            }
        } else {
            advance_turn();
        }
    }
}

/* ============================
   PARSEO Y DESPACHO DE MENSAJES
   ============================ */

int find_player_by_name(const char *name) {
    for (int i = 0; i < game.player_count; i++) {
        if (strcmp(game.players[i].name, name) == 0) return i;
    }
    return -1;
}

CardType parse_card(const char *name) {
    for (int i = 0; i < CARD_COUNT; i++) {
        if (strcmp(CARD_NAMES[i], name) == 0) return (CardType)i;
    }
    return -1;
}
void reset_server() {
    printf("[SERVER] Todos los humanos se desconectaron. Reseteando sala...\n");
    game.started = 0;
    game.player_count = 0;
    game.ready_count = 0;
    game.attacks_pending = 0;
    game.nope_window = 0;
    game.cpu_mode = 0;
    
    int old_cpu = game.cpu_idx;
    game.cpu_idx = -1; /* Esto le dirá al hilo del CPU viejo que debe morir */
    
    if (old_cpu >= 0) {
        /* Despierta al CPU para que lea que cpu_idx es -1 y termine su proceso */
        pthread_cond_broadcast(&game.cpu_cond); 
    }
}
void *cpu_agent_thread(void *arg);

void handle_message(int player_idx, char *msg) {
    /* Formato: TIPO|JUGADOR|DATOS */
    char type[64], player[MAX_NAME], data[MAX_MSG];
    type[0] = player[0] = data[0] = '\0';

    char *tok = strtok(msg, "|");
    if (tok) strncpy(type, tok, sizeof(type)-1);
    tok = strtok(NULL, "|");
    if (tok) strncpy(player, tok, sizeof(player)-1);
    tok = strtok(NULL, "\n");
    if (tok) strncpy(data, tok, sizeof(data)-1);

    pthread_mutex_lock(&game.lock);

    /* JOIN: jugador se une */
    if (strcmp(type, MSG_JOIN) == 0) {
        
        /* Si este es el primer jugador en entrar (slot 0), él decide el modo */
        if (player_idx == 0 && !game.started) {
            if (strstr(data, "mode=cpu")) {
                game.cpu_mode = 1;
                /* El humano ocupa el slot 0. Creamos al CPU en el slot 1. */
                int ci = game.player_count++; 
                strncpy(game.players[ci].name, "CPU", MAX_NAME-1);
                game.players[ci].fd = -1;
                game.players[ci].is_cpu = 1;
                game.players[ci].connected = 1;
                game.players[ci].alive = 0;
                game.players[ci].hand.count = 0;
                game.cpu_idx = ci;

                /* Lanzar thread del agente CPU */
                int *cpu_idx_ptr = malloc(sizeof(int));
                *cpu_idx_ptr = ci;
                pthread_t cpu_tid;
                pthread_create(&cpu_tid, NULL, cpu_agent_thread, cpu_idx_ptr);
                pthread_detach(cpu_tid);
                printf("[SERVER] Sala creada en modo VS CPU\n");
            } else {
                game.cpu_mode = 0;
                game.cpu_idx = -1;
                printf("[SERVER] Sala creada en modo MULTIJUGADOR\n");
            }
        }

        /* Registrar al jugador humano */
        strncpy(game.players[player_idx].name, player, MAX_NAME-1);
        game.players[player_idx].connected = 1;
        
        char buf[64];
        snprintf(buf, sizeof(buf), "index=%d,total=%d,cpu_mode=%d", player_idx, game.player_count, game.cpu_mode);
        send_msg(game.players[player_idx].fd, MSG_WELCOME, player, buf);
        printf("[SERVER] Jugador '%s' se unió (slot %d)\n", player, player_idx);
        
        /* Si es multijugador, avisar cuántos faltan por dar READY */
        if (!game.cpu_mode) {
            int human_count = 0;
            for (int i = 0; i < game.player_count; i++)
                if (!game.players[i].is_cpu) human_count++;
            char rbuf[64];
            snprintf(rbuf, sizeof(rbuf), "ready=%d,total=%d", game.ready_count, human_count);
            broadcast("READY_STATUS", "", rbuf);
        }
        pthread_mutex_unlock(&game.lock);
        return;
    }
    /* READY: todos listos, iniciar */
    if (strcmp(type, MSG_READY) == 0) {
        if (!game.started) {
            game.ready_count++;
            /* Contar humanos (no CPU) */
            int human_count = 0;
            for (int i = 0; i < game.player_count; i++)
                if (!game.players[i].is_cpu) human_count++;
            /* Broadcast cuántos están listos */
            char rbuf[64];
            snprintf(rbuf, sizeof(rbuf), "ready=%d,total=%d", game.ready_count, human_count);
            broadcast("READY_STATUS", "", rbuf);
            printf("[SERVER] Listos: %d/%d\n", game.ready_count, human_count);
            /* Iniciar cuando todos los humanos están listos */
            if (game.ready_count >= human_count && human_count >= 1) {
                printf("[SERVER] Iniciando juego con %d jugadores\n", game.player_count);
                start_game();
            }
        }
        pthread_mutex_unlock(&game.lock);
        return;
    }

    if (!game.started) {
        send_msg(game.players[player_idx].fd, MSG_ERROR, "", "game_not_started");
        pthread_mutex_unlock(&game.lock);
        return;
    }

    /* Verificar que es el turno del jugador */
    int is_my_turn = (game.current_turn == player_idx);

    /* PLAY: jugar una carta */
    if (strcmp(type, MSG_PLAY) == 0) {
        /* data puede ser: card=SKIP o card=FAVOR,target=Juan */
        char card_name[64] = "", target_name[64] = "";
        sscanf(data, "card=%63[^,],target=%63s", card_name, target_name);

        CardType card = parse_card(card_name);
        if (card < 0) {
            send_msg(game.players[player_idx].fd, MSG_ERROR, "", "invalid_card");
            pthread_mutex_unlock(&game.lock);
            return;
        }

        /* NOPE puede jugarse fuera de turno */
        if (card == CARD_NOPE) {
            if (game.nope_window && hand_has(&game.players[player_idx].hand, CARD_NOPE)) {
                hand_remove(&game.players[player_idx].hand, CARD_NOPE);
                deck_push(&game.discard, CARD_NOPE);
                game.nope_count++;
                char buf[64];
                snprintf(buf, sizeof(buf), "count=%d,by=%s", game.nope_count, player);
                broadcast(MSG_NOPED, player, buf);
                send_hand(player_idx);
            }
            pthread_mutex_unlock(&game.lock);
            return;
        }

        if (!is_my_turn) {
            send_msg(game.players[player_idx].fd, MSG_ERROR, "", "not_your_turn");
            pthread_mutex_unlock(&game.lock);
            return;
        }

        if (!hand_has(&game.players[player_idx].hand, card)) {
            send_msg(game.players[player_idx].fd, MSG_ERROR, "", "card_not_in_hand");
            pthread_mutex_unlock(&game.lock);
            return;
        }

        hand_remove(&game.players[player_idx].hand, card);
        deck_push(&game.discard, card);

        /* Abrir ventana de NOPE (1 segundo) antes de ejecutar */
        game.nope_window = 1;
        game.nope_target_card = card;
        game.nope_target_player = player_idx;
        game.nope_count = 0;

        char nope_buf[64];
        snprintf(nope_buf, sizeof(nope_buf), "card=%s,by=%s", card_name, player);
        broadcast(MSG_NOPE_WINDOW, player, nope_buf);

        pthread_mutex_unlock(&game.lock);
        sleep(5); /* ventana de nope */
        pthread_mutex_lock(&game.lock);

        game.nope_window = 0;

        /* CPU evalúa si nopear la carta del humano */
        if (game.cpu_idx >= 0 && game.nope_target_player != game.cpu_idx) {
            if (cpu_should_nope(game.nope_target_card)) {
                int ci = game.cpu_idx;
                hand_remove(&game.players[ci].hand, CARD_NOPE);
                deck_push(&game.discard, CARD_NOPE);
                game.nope_count++;
                char nbuf[64];
                snprintf(nbuf, sizeof(nbuf), "count=%d,by=%s",
                         game.nope_count, game.players[ci].name);
                broadcast(MSG_NOPED, game.players[ci].name, nbuf);
                printf("[CPU] Nopeo carta %s!\n", CARD_NAMES[game.nope_target_card]);
            }
        }

        /* Si nope_count es impar, la acción fue nopeada */
        if (game.nope_count % 2 == 1) {
            broadcast(MSG_NOPED, "", "final=1");
            pthread_mutex_unlock(&game.lock);
            return;
        }

        /* Ejecutar efecto de la carta */
        switch (card) {
            case CARD_SKIP:
                effect_skip(player_idx);
                break;
            case CARD_ATTACK:
                effect_attack(player_idx);
                break;
            case CARD_SHUFFLE:
                effect_shuffle(player_idx);
                break;
            case CARD_SEE_THE_FUTURE:
                effect_see_the_future(player_idx);
                break;
            case CARD_FAVOR: {
                int target = find_player_by_name(target_name);
                if (target < 0 || !game.players[target].alive) {
                    send_msg(game.players[player_idx].fd, MSG_ERROR, "", "invalid_target");
                    break;
                }
                effect_favor(player_idx, target);
                break;
            }
            default:
                break;
        }

        send_hand(player_idx);
    }

    /* DRAW: robar carta */
    else if (strcmp(type, MSG_DRAW) == 0) {
        if (!is_my_turn) {
            send_msg(game.players[player_idx].fd, MSG_ERROR, "", "not_your_turn");
            pthread_mutex_unlock(&game.lock);
            return;
        }
        process_draw(player_idx);
    }

    /* INSERT: insertar EK en posición del mazo */
    else if (strcmp(type, MSG_INSERT) == 0) {
        int pos = 0;
        sscanf(data, "pos=%d", &pos);
        deck_insert(&game.deck, CARD_EXPLODING_KITTEN, pos);
        broadcast_state();
        advance_turn();
    }

    /* CPU_INSERT: el agente inserta el EK (llamado internamente) */
    else if (strcmp(type, "CPU_INSERT") == 0) {
        int pos = cpu_choose_insert_pos();
        deck_insert(&game.deck, CARD_EXPLODING_KITTEN, pos);
        printf("[CPU] Inserto EK en posicion %d\n", pos);
        broadcast_state();
        advance_turn();
    }

    /* FAVOR_GIVE: dar carta cuando te piden favor */
    else if (strcmp(type, MSG_FAVOR_GIVE) == 0) {
        char card_name[64] = "", to_name[64] = "";
        sscanf(data, "card=%63[^,],to=%63s", card_name, to_name);
        CardType card = parse_card(card_name);
        int to = find_player_by_name(to_name);
        if (card >= 0 && to >= 0 && hand_has(&game.players[player_idx].hand, card)) {
            hand_remove(&game.players[player_idx].hand, card);
            hand_add(&game.players[to].hand, card);
            send_hand(player_idx);
            send_hand(to);
            char buf[128];
            snprintf(buf, sizeof(buf), "card=%s,from=%s,to=%s",
                     card_name, player, to_name);
            broadcast(MSG_CARD_PLAYED, player, buf);
        }
    }

    pthread_mutex_unlock(&game.lock);
}

/* ============================
   THREAD POR JUGADOR
   ============================ */

typedef struct {
    int fd;
    int player_idx;
} ThreadArg;

void *player_thread(void *arg) {
    ThreadArg *ta = (ThreadArg *)arg;
    int fd = ta->fd;
    int idx = ta->player_idx;
    free(ta);

    char buf[MAX_MSG];
    char leftover[MAX_MSG] = "";

    printf("[SERVER] Thread iniciado para jugador slot %d\n", idx);

    while (1) {
        char tmp[MAX_MSG];
        int n = recv(fd, tmp, sizeof(tmp) - 1, 0);
        if (n <= 0) {
            printf("[SERVER] Jugador %s desconectado\n", game.players[idx].name);
            break;
        }
        tmp[n] = '\0';

        /* Acumular en leftover para manejar mensajes parciales */
        strncat(leftover, tmp, sizeof(leftover) - strlen(leftover) - 1);

        /* Procesar mensajes completos (terminados en \n) */
        char *line;
        char copy[MAX_MSG];
        strncpy(copy, leftover, sizeof(copy));
        leftover[0] = '\0';

        char *saveptr;
        line = strtok_r(copy, "\n", &saveptr);
        while (line) {
            char *next = strtok_r(NULL, "\n", &saveptr);
            if (next == NULL && tmp[n-1] != '\n') {
                /* último fragmento sin \n: incompleto, guardar */
                strncpy(leftover, line, sizeof(leftover));
            } else {
                printf("[SERVER] Recibido de slot %d: %s\n", idx, line);
                handle_message(idx, line);
            }
            line = next;
        }
    }

    pthread_mutex_lock(&game.lock);
    game.players[idx].connected = 0;
    game.players[idx].fd = -1;

    int humans_online = 0;
    for (int i = 0; i < game.player_count; i++) {
        if (!game.players[i].is_cpu && game.players[i].connected) {
            humans_online++;
        }
    }

    /* Si ya no hay humanos en la sala (todos se rindieron o cerraron la pestaña) */
    if (humans_online == 0) {
        reset_server();
    }
    pthread_mutex_unlock(&game.lock);
    close(fd);
    return NULL;
}

/* ============================
   FORWARD DECLARATIONS PARA EL AGENTE CPU
   ============================ */
CardType deck_peek(Deck *d, int offset);
void deck_push(Deck *d, CardType c);
void deck_shuffle(Deck *d);
void deck_insert(Deck *d, CardType c, int pos);
void hand_add(Hand *h, CardType c);
int  hand_remove(Hand *h, CardType c);
int  hand_has(Hand *h, CardType c);
void send_hand(int player_idx);
void send_msg(int fd, const char *type, const char *player, const char *data);
void broadcast(const char *type, const char *player, const char *data);
void broadcast_state(void);
void advance_turn(void);
void process_draw(int player_idx);


/* ============================
   AGENTE CPU — SISTEMA DE PERCEPCION Y DECISION
   ============================
   Arquitectura de agente reactivo:
     Percibir(estado) -> Razonar(heuristica) -> Actuar(accion)
   El agente corre en su propio pthread y espera señales
   de la variable de condición cpu_cond.
   ============================ */

/* --- Percepción: evalúa el peligro actual --- */
typedef struct {
    int deck_size;          /* cartas restantes en el mazo */
    int has_defuse;         /* ¿tiene defuse? */
    int has_skip;
    int has_attack;
    int has_nope;
    int has_shuffle;
    int has_see_future;
    int has_favor;
    int hand_size;
    int ek_known_top;       /* ¿sabe que hay EK en el tope? */
    int danger_level;       /* 0=bajo 1=medio 2=alto 3=crítico */
} CpuPerception;

CpuPerception cpu_perceive(int cpu_idx) {
    CpuPerception p = {0};
    Player *cpu = &game.players[cpu_idx];

    p.deck_size    = game.deck.top + 1;
    p.hand_size    = cpu->hand.count;
    p.has_defuse   = hand_has(&cpu->hand, CARD_DEFUSE);
    p.has_skip     = hand_has(&cpu->hand, CARD_SKIP);
    p.has_attack   = hand_has(&cpu->hand, CARD_ATTACK);
    p.has_nope     = hand_has(&cpu->hand, CARD_NOPE);
    p.has_shuffle  = hand_has(&cpu->hand, CARD_SHUFFLE);
    p.has_see_future = hand_has(&cpu->hand, CARD_SEE_THE_FUTURE);
    p.has_favor    = hand_has(&cpu->hand, CARD_FAVOR);
    p.ek_known_top = game.cpu_saw_ek && game.cpu_ek_pos == 0;

    /* Calcular nivel de peligro */
    if (p.ek_known_top) {
        p.danger_level = 3; /* EK confirmado en el tope */
    } else if (p.deck_size <= 3) {
        p.danger_level = 2; /* mazo casi vacío */
    } else if (p.deck_size <= 8) {
        p.danger_level = 1;
    } else {
        p.danger_level = 0;
    }

    return p;
}

/* --- Decisión: elige la mejor acción --- */
typedef enum {
    CPU_ACT_DRAW,
    CPU_ACT_PLAY_SKIP,
    CPU_ACT_PLAY_ATTACK,
    CPU_ACT_PLAY_SHUFFLE,
    CPU_ACT_PLAY_SEE_FUTURE,
    CPU_ACT_PLAY_FAVOR,
} CpuAction;

CpuAction cpu_decide(CpuPerception *p, int attacks_pending) {
    /*
     * Árbol de decisión del agente:
     *
     * 1. Si tiene ATTACK y hay ataques pendientes → esquivar con SKIP o ATTACK
     * 2. Si EK conocido en el tope → usar SKIP, ATTACK o SHUFFLE (en ese orden)
     * 3. Si peligro crítico y tiene cartas de escape → usarlas
     * 4. Si peligro alto y tiene SEE_THE_FUTURE → usarlo para percibir mejor
     * 5. Si peligro medio y tiene ATTACK → atacar al humano
     * 6. Si no → robar (aceptar el riesgo)
     */

    /* Situación de emergencia: ataques acumulados */
    if (attacks_pending >= 2) {
        if (p->has_attack)   return CPU_ACT_PLAY_ATTACK;  /* rebotar ataque */
        if (p->has_skip)     return CPU_ACT_PLAY_SKIP;
    }

    /* EK confirmado en el tope: escapar a toda costa */
    if (p->ek_known_top) {
        if (p->has_skip)     return CPU_ACT_PLAY_SKIP;
        if (p->has_attack)   return CPU_ACT_PLAY_ATTACK;
        if (p->has_shuffle)  return CPU_ACT_PLAY_SHUFFLE;
    }

    /* Peligro crítico (mazo muy pequeño) */
    if (p->danger_level >= 2) {
        if (p->has_skip)     return CPU_ACT_PLAY_SKIP;
        if (p->has_attack)   return CPU_ACT_PLAY_ATTACK;
        if (p->has_shuffle)  return CPU_ACT_PLAY_SHUFFLE;
    }

    /* Sin información: usar SEE_THE_FUTURE para percibir */
    if (p->has_see_future && !game.cpu_saw_ek) {
        return CPU_ACT_PLAY_SEE_FUTURE;
    }

    /* Peligro medio o bajo: atacar al humano si conviene */
    if (p->danger_level <= 1 && p->has_attack) {
        /* Atacar con probabilidad 60% para no ser predecible */
        if (rand() % 10 < 6) return CPU_ACT_PLAY_ATTACK;
    }

    /* Pedir favor si tenemos pocas cartas */
    if (p->has_favor && p->hand_size <= 3 && p->danger_level >= 1) {
        return CPU_ACT_PLAY_FAVOR;
    }

    return CPU_ACT_DRAW;
}

/* --- Acción: ejecutar la decisión en el juego --- */

void cpu_execute(int cpu_idx, CpuAction action) {
    Hand *hand = &game.players[cpu_idx].hand;
    const char *cpu_name = game.players[cpu_idx].name;

    /* Pequeña pausa para simular "pensar" (0.5-1.5 seg) */
    int think_ms = 500 + rand() % 1000;
    pthread_mutex_unlock(&game.lock);
    usleep(think_ms * 1000);
    pthread_mutex_lock(&game.lock);

    /* Verificar que siga siendo su turno (pudo haber cambiado) */
    if (game.current_turn != cpu_idx || !game.players[cpu_idx].alive) return;

    switch (action) {
        case CPU_ACT_PLAY_SKIP:
            hand_remove(hand, CARD_SKIP);
            deck_push(&game.discard, CARD_SKIP);
            printf("[CPU] %s juega SKIP\n", cpu_name);
            broadcast("CARD_PLAYED", cpu_name, "SKIP");
            advance_turn();
            break;

        case CPU_ACT_PLAY_ATTACK:
            hand_remove(hand, CARD_ATTACK);
            deck_push(&game.discard, CARD_ATTACK);
            printf("[CPU] %s juega ATTACK\n", cpu_name);
            broadcast("CARD_PLAYED", cpu_name, "ATTACK");
            game.attacks_pending += 2;
            advance_turn();
            break;

        case CPU_ACT_PLAY_SHUFFLE:
            hand_remove(hand, CARD_SHUFFLE);
            deck_push(&game.discard, CARD_SHUFFLE);
            printf("[CPU] %s juega SHUFFLE\n", cpu_name);
            broadcast("CARD_PLAYED", cpu_name, "SHUFFLE");
            deck_shuffle(&game.deck);
            /* Olvidar lo que sabía del EK */
            game.cpu_saw_ek = 0;
            game.cpu_ek_pos = -1;
            broadcast_state();
            /* Shuffle no termina el turno: ahora debe robar */
            process_draw(cpu_idx);
            break;

        case CPU_ACT_PLAY_SEE_FUTURE:
            hand_remove(hand, CARD_SEE_THE_FUTURE);
            deck_push(&game.discard, CARD_SEE_THE_FUTURE);
            printf("[CPU] %s juega SEE_THE_FUTURE\n", cpu_name);
            broadcast("CARD_PLAYED", cpu_name, "SEE_THE_FUTURE");
            /* Mirar las 3 cartas del tope y memorizar */
            game.cpu_saw_ek = 0;
            game.cpu_ek_pos = -1;
            for (int i = 0; i <= 2 && i <= game.deck.top; i++) {
                if (deck_peek(&game.deck, i) == CARD_EXPLODING_KITTEN) {
                    game.cpu_saw_ek = 1;
                    game.cpu_ek_pos = i;
                    printf("[CPU] ¡EK detectado en posición %d!\n", i);
                    break;
                }
            }
            /* Ahora decide de nuevo con nueva información */
            {
                CpuPerception p2 = cpu_perceive(cpu_idx);
                CpuAction next = cpu_decide(&p2, game.attacks_pending);
                if (next != CPU_ACT_PLAY_SEE_FUTURE) /* evitar loop */
                    cpu_execute(cpu_idx, next);
                else
                    process_draw(cpu_idx);
            }
            break;

        case CPU_ACT_PLAY_FAVOR: {
            /* Pedir carta al humano */
            int human_idx = (cpu_idx == 0) ? 1 : 0;
            if (game.players[human_idx].alive && game.players[human_idx].hand.count > 0) {
                hand_remove(hand, CARD_FAVOR);
                deck_push(&game.discard, CARD_FAVOR);
                printf("[CPU] %s juega FAVOR contra %s\n", cpu_name, game.players[human_idx].name);
                broadcast("CARD_PLAYED", cpu_name, "FAVOR");
                /* CPU toma una carta aleatoria del humano */
                int steal_idx = rand() % game.players[human_idx].hand.count;
                CardType stolen = game.players[human_idx].hand.cards[steal_idx];
                game.players[human_idx].hand.cards[steal_idx] =
                    game.players[human_idx].hand.cards[--game.players[human_idx].hand.count];
                hand_add(hand, stolen);
                char buf[128];
                snprintf(buf, sizeof(buf), "cpu_stole=%s", CARD_NAMES[stolen]);
                broadcast("STATE", cpu_name, buf);
                /* Mandar mano actualizada al humano */
                if (game.players[human_idx].fd > 0)
                    send_hand(human_idx);
            }
            process_draw(cpu_idx);
            break;
        }

        case CPU_ACT_DRAW:
        default:
            printf("[CPU] %s roba carta\n", cpu_name);
            process_draw(cpu_idx);
            break;
    }
}

/* --- Respuesta al NOPE del humano --- */
int cpu_should_nope(CardType human_card) {
    /* El CPU nopea si la carta es peligrosa y tiene NOPE */
    if (!hand_has(&game.players[game.cpu_idx].hand, CARD_NOPE)) return 0;
    /* Nopear ATTACK con 80% de probabilidad */
    if (human_card == CARD_ATTACK  && rand() % 10 < 8) return 1;
    /* Nopear FAVOR con 90% */
    if (human_card == CARD_FAVOR   && rand() % 10 < 9) return 1;
    /* Nopear SHUFFLE con 40% (puede ser bueno o malo) */
    if (human_card == CARD_SHUFFLE && rand() % 10 < 4) return 1;
    return 0;
}

/* --- Inserción inteligente del EK tras defusar --- */
int cpu_choose_insert_pos(void) {
    int deck_sz = game.deck.top + 1;
    if (deck_sz <= 1) return 0;
    /* Insertar en posición aleatoria entre 30% y 70% del mazo */
    int lo = deck_sz * 3 / 10;
    int hi = deck_sz * 7 / 10;
    if (lo >= hi) return deck_sz / 2;
    return lo + rand() % (hi - lo + 1);
}

/* --- Thread principal del agente CPU --- */
void *cpu_agent_thread(void *arg) {
    int cpu_idx = *(int*)arg;
    free(arg);

    printf("[CPU] Agente iniciado para slot %d\n", cpu_idx);

    pthread_mutex_lock(&game.lock);

    while (1) {
        /* Esperar a que sea el turno del CPU */
        while (game.current_turn != cpu_idx || !game.started ||
               !game.players[cpu_idx].alive) {
            pthread_cond_wait(&game.cpu_cond, &game.lock);
            
            /* NUEVO: Si el juego se reseteó, el CPU debe terminar su hilo */
            if (game.cpu_idx != cpu_idx) {
                pthread_mutex_unlock(&game.lock);
                printf("[CPU] Hilo del agente terminando (sala reseteada)\n");
                return NULL;
            }

            /* Verificar si el juego terminó normalmente */
            if (game.alive_count <= 1 && game.started) {
                pthread_mutex_unlock(&game.lock);
                printf("[CPU] Agente terminando (juego acabó)\n");
                return NULL;
            }
        }

        printf("[CPU] Es mi turno (slot %d)\n", cpu_idx);

        /* Percibir → Decidir → Actuar */
        CpuPerception perc = cpu_perceive(cpu_idx);
        CpuAction action = cpu_decide(&perc, game.attacks_pending);

        printf("[CPU] Peligro=%d, Acción=%d\n", perc.danger_level, action);

        cpu_execute(cpu_idx, action);
    }

    pthread_mutex_unlock(&game.lock);
    return NULL;
}




/* ============================
   MAIN - SERVIDOR TCP
   ============================ */

int main(int argc, char *argv[]) {
    int port = (argc > 1) ? atoi(argv[1]) : PORT_DEFAULT;

    /* Inicializar estado del juego */
    memset(&game, 0, sizeof(game));
    pthread_mutex_init(&game.lock, NULL);
    pthread_cond_init(&game.cpu_cond, NULL);
    game.cpu_idx = -1;
    game.ready_count = 0;
    game.cpu_mode = 0;
    game.cpu_saw_ek = 0;
    game.cpu_ek_pos = -1;
    for (int i = 0; i < MAX_PLAYERS; i++) {
        game.players[i].fd = -1;
        game.players[i].is_cpu = 0;
    }

    /* Crear socket del servidor */
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { perror("socket"); exit(1); }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); exit(1);
    }
    if (listen(server_fd, BACKLOG) < 0) {
        perror("listen"); exit(1);
    }

    /* Si se pasa --cpu, registrar jugador CPU automáticamente */
    int cpu_mode = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cpu") == 0) cpu_mode = 1;
    }



    printf("[SERVER] Exploding Kittens escuchando en puerto %d\n", port);
    printf("[SERVER] Esperando jugadores (máx %d)...\n", MAX_PLAYERS);

    while (1) {
        struct sockaddr_in client_addr;
        socklen_t addrlen = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &addrlen);
        if (client_fd < 0) { perror("accept"); continue; }

        pthread_mutex_lock(&game.lock);

        if (game.started) {
            send_msg(client_fd, MSG_ERROR, "", "game_already_started");
            close(client_fd);
            pthread_mutex_unlock(&game.lock);
            continue;
        }

        /* En modo CPU solo se acepta 1 jugador humano */
        int human_slots = game.player_count;
        for (int _i = 0; _i < game.player_count; _i++)
            if (game.players[_i].is_cpu) human_slots--;
        if (game.cpu_mode && human_slots >= 1) {
            send_msg(client_fd, MSG_ERROR, "", "cpu_mode_full");
            close(client_fd);
            pthread_mutex_unlock(&game.lock);
            continue;
        }
        if (!game.cpu_mode && game.player_count >= MAX_PLAYERS) {
            send_msg(client_fd, MSG_ERROR, "", "game_full");
            close(client_fd);
            pthread_mutex_unlock(&game.lock);
            continue;
        }

        int idx = game.player_count++;
        game.players[idx].fd = client_fd;
        game.players[idx].hand.count = 0;
        game.players[idx].alive = 0;
        game.players[idx].connected = 0;

        pthread_mutex_unlock(&game.lock);

        /* Lanzar thread para este jugador */
        ThreadArg *ta = malloc(sizeof(ThreadArg));
        ta->fd = client_fd;
        ta->player_idx = idx;

        pthread_t tid;
        pthread_create(&tid, NULL, player_thread, ta);
        pthread_detach(tid);

        printf("[SERVER] Nueva conexión desde %s (slot %d)\n",
               inet_ntoa(client_addr.sin_addr), idx);
    }

    close(server_fd);
    pthread_mutex_destroy(&game.lock);
    return 0;
}
