/*
 * EXPLODING KITTENS - Cliente de Prueba (Terminal) - FIXED
 * Compilar: gcc -o client client_fixed.c -lpthread
 * Ejecutar: ./client localhost 8080 NombreJugador
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>

#define MAX_MSG 512
#define MSG_JOIN "JOIN"

int sock_fd;
char my_name[32];

void *recv_thread(void *arg) {
    (void)arg;
    char leftover[MAX_MSG] = "";

    while (1) {
        char tmp[MAX_MSG];
        int n = recv(sock_fd, tmp, sizeof(tmp)-1, 0);
        if (n <= 0) {
            printf("\n[CLIENTE] Servidor desconectado.\n");
            exit(0);
        }
        tmp[n] = '\0';
        strncat(leftover, tmp, sizeof(leftover) - strlen(leftover) - 1);

        char copy[MAX_MSG];
        strncpy(copy, leftover, sizeof(copy));
        leftover[0] = '\0';

        char *saveptr, *line;
        line = strtok_r(copy, "\n", &saveptr);
        while (line) {
            char *next = strtok_r(NULL, "\n", &saveptr);

            char type[64]="", player[32]="", data[MAX_MSG]="";
            char linecopy[MAX_MSG];
            strncpy(linecopy, line, sizeof(linecopy));
            char *t = strtok(linecopy, "|");
            if (t) strncpy(type, t, sizeof(type)-1);
            t = strtok(NULL, "|");
            if (t) strncpy(player, t, sizeof(player)-1);
            t = strtok(NULL, "\n");
            if (t) strncpy(data, t, sizeof(data)-1);

            if (strcmp(type, "WELCOME") == 0)
                printf("\n✅ Bienvenido al juego! (%s)\n> ", data);
            else if (strcmp(type, "GAME_START") == 0)
                printf("\n🎮 ¡EL JUEGO COMENZÓ!\n> ");
            else if (strcmp(type, "HAND") == 0)
                printf("\n🃏 Tu mano: %s\n> ", data);
            else if (strcmp(type, "TURN") == 0) {
                if (strcmp(player, my_name) == 0)
                    printf("\n⭐ ES TU TURNO! Juega una carta o escribe 'draw'\n> ");
                else
                    printf("\n⏳ Turno de: %s\n> ", player);
            }
            else if (strcmp(type, "STATE") == 0)
                printf("📊 Estado: %s\n> ", data);
            else if (strcmp(type, "CARD_PLAYED") == 0)
                printf("🎴 %s jugó: %s\n> ", player, data);
            else if (strcmp(type, "DREW_CARD") == 0) {
                if (strstr(data, "HIDDEN"))
                    printf("🎲 %s robó una carta\n> ", player);
                else
                    printf("🎲 Robaste: %s\n> ", data);
            }
            else if (strcmp(type, "FUTURE") == 0)
                printf("🔮 Próximas 3 cartas: %s\n> ", data);
            else if (strcmp(type, "EXPLODED") == 0)
                printf("\n💥 ¡%s EXPLOTÓ!\n> ", player);
            else if (strcmp(type, "DEFUSED") == 0)
                printf("\n😅 %s defusó el Exploding Kitten!\n> ", player);
            else if (strcmp(type, "INSERT_POS") == 0)
                printf("\n📥 ¿En qué posición insertas el EK? (%s)\n   Escribe: insert pos=N  (0=tope, N=fondo)\n> ", data);
            else if (strcmp(type, "FAVOR_REQ") == 0)
                printf("\n🙏 %s te pide una carta! Escribe:\n   favor_give card=CARTA to=%s\n> ", player, player);
            else if (strcmp(type, "NOPE_WIN") == 0)
                printf("\n🚫 %s jugó %s — tienes 1 seg para nopear: play NOPE\n> ", player, data);
            else if (strcmp(type, "NOPED") == 0)
                printf("\n🚫 ¡NOPEADO! (%s)\n> ", data);
            else if (strcmp(type, "WINNER") == 0)
                printf("\n🏆 ¡¡¡%s GANÓ EL JUEGO!!!\n> ", player);
            else if (strcmp(type, "ERROR") == 0)
                printf("\n❌ Error: %s\n> ", data);
            else
                printf("[%s] %s | %s\n> ", type, player, data);

            fflush(stdout);
            line = next;
        }
    }
    return NULL;
}

void send_cmd(const char *type, const char *data) {
    char buf[MAX_MSG];
    snprintf(buf, sizeof(buf), "%s|%s|%s\n", type, my_name, data ? data : "");
    send(sock_fd, buf, strlen(buf), 0);
}

void print_help() {
    printf("\n=== COMANDOS ===\n");
    printf("  ready                          → Iniciar partida\n");
    printf("  play CARTA                     → Jugar carta (ej: play SKIP)\n");
    printf("  play FAVOR target=NOMBRE       → Jugar favor\n");
    printf("  draw                           → Robar carta\n");
    printf("  insert pos=N                   → Insertar EK (0=tope)\n");
    printf("  favor_give card=CARTA to=NOMBRE→ Dar carta\n");
    printf("  help                           → Esta ayuda\n");
    printf("  CARTAS: SKIP ATTACK SHUFFLE SEE_THE_FUTURE FAVOR NOPE\n\n");
}

int main(int argc, char *argv[]) {
    if (argc < 4) {
        printf("Uso: %s <host> <puerto> <nombre>\n", argv[0]);
        return 1;
    }

    strncpy(my_name, argv[3], 31);
    int port = atoi(argv[2]);

    sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd < 0) { perror("socket"); return 1; }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, argv[1], &addr.sin_addr);

    if (connect(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect"); return 1;
    }

    /* Primero lanzar el thread receptor */
    pthread_t tid;
    pthread_create(&tid, NULL, recv_thread, NULL);
    pthread_detach(tid);

    /* Pequeña pausa para que el thread esté listo */
    usleep(100000); /* 100ms */

    /* Enviar JOIN */
    send_cmd(MSG_JOIN, "");

    printf("🐱 Conectado como '%s'\n", my_name);
    print_help();
    printf("> ");
    fflush(stdout);

    char line[MAX_MSG];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\n")] = '\0';
        if (strlen(line) == 0) { printf("> "); fflush(stdout); continue; }

        if (strcmp(line, "help") == 0) {
            print_help();
        } else if (strcmp(line, "ready") == 0) {
            send_cmd("READY", "");
        } else if (strcmp(line, "draw") == 0) {
            send_cmd("DRAW", "");
        } else if (strncmp(line, "play ", 5) == 0) {
            char rest[MAX_MSG];
            strncpy(rest, line + 5, sizeof(rest));
            char card[64]="", target[64]="";
            char data[MAX_MSG];
            if (sscanf(rest, "%63s target=%63s", card, target) == 2)
                snprintf(data, sizeof(data), "card=%s,target=%s", card, target);
            else
                snprintf(data, sizeof(data), "card=%s", rest);
            send_cmd("PLAY", data);
        } else if (strncmp(line, "insert ", 7) == 0) {
            send_cmd("INSERT", line + 7);
        } else if (strncmp(line, "favor_give ", 11) == 0) {
            send_cmd("FAVOR_GIVE", line + 11);
        } else {
            printf("Comando no reconocido. Escribe 'help'\n");
        }
        printf("> ");
        fflush(stdout);
    }

    close(sock_fd);
    return 0;
}
