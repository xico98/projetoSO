#include "api.h"
#include "../common/parser.h"
#include "../common/filesystem.h"

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>

/**
 * Converte um caminho relativo em absoluto (o servidor pode estar a correr
 * noutra pasta). Se não conseguir, deixa o caminho como está.
 */
static void make_absolute(char *path, size_t size){
    char abs_path[MAX_PATH_SIZE];
    if (absolute_path(path, abs_path, sizeof(abs_path)) == 0) {
        snprintf(path, size, "%s", abs_path);
    }
}

/**
 * Lê comandos de fd e executa-os através da API cliente,
 * até ao fim do ficheiro (EOF) ou ao comando Q.
 */
static void process_commands(int fd){
    while (1) {
        switch (get_next_command(fd)) {
            case CMD_DEFINE: {
                VMType vmtype;

                if (parse_define(fd, &vmtype) != 0) {
                    fprintf(stderr, "Invalid define command. See H (help) for usage.\n");
                    break;
                }

                make_absolute(vmtype.input_folder, sizeof(vmtype.input_folder));
                make_absolute(vmtype.exec_path, sizeof(vmtype.exec_path));

                if (cloudIst_define(vmtype) != 0) {
                    fprintf(stderr, "Failed to define VM.\n");
                    break;
                }

                printf("VM successfully defined!\n");
                break;
            }

            case CMD_RESERVE: {
                Reservation reservation = {0};

                size_t num_items = parse_reserve(fd, &reservation, MAX_RESERVATIONS_ITEMS);
                if (num_items == 0) {
                    fprintf(stderr, "Invalid reserve command. See H (help) for usage.\n");
                    break;
                }

                if (cloudIst_reserve(reservation) != 0) {
                    fprintf(stderr, "Failed to reserve VMs.\n");
                    break;
                }

                printf("Reservation made successfully!\n");
                break;
            }

            case CMD_EXECUTE: {
                char id[MAX_STRING_SIZE];

                if (parse_execute(fd, id) != 0) {
                    fprintf(stderr, "Invalid execute command. See H (help) for usage.\n");
                    break;
                }

                if (cloudIst_run(id) != 0) {
                    fprintf(stderr, "Failed to execute reservation.\n");
                    break;
                }

                printf("Reservation started!\n");
                break;
            }

            case CMD_LIST:
                if (cloudIst_list_vms() != 0) {
                    fprintf(stderr, "Failed to list VMs.\n");
                }
                break;

            case CMD_WAIT: {
                // o E é executado só no cliente
                unsigned int delay_ms;

                if (parse_wait(fd, &delay_ms) != 0) {
                    fprintf(stderr, "Invalid wait command. See H (help) for usage.\n");
                    break;
                }

                struct timespec delay = { delay_ms / 1000, (delay_ms % 1000) * 1000000L };
                nanosleep(&delay, NULL);
                break;
            }

            case CMD_HELP:
                printf(
                    "Spaces between arguments are allowed, but not after command end.\n"
                    "Available commands:\n"
                    " D <VM_TYPE_ID> <INPUT_FOLDER> <EXECUTABLE_PATH> <RAM_NEEDED> <DISK_NEEDED> <VCPU_NEEDED_COUNT>\n"
                    " R <RESERVATION_ID> [<VM_TYPE_ID> <COUNT> <SERVER_ID>]+\n"
                    " A <RESERVATION_ID>\n"
                    " L\n"
                    " E <DELAY_MS>\n"
                    " H\n"
                    " Q\n"
                );
                break;

            case CMD_INVALID:
                fprintf(stderr, "Invalid Command. See H (help) for usage.\n");
                break;

            case CMD_EMPTY:
                break;

            case CMD_QUIT:
            case EOC:
                return;
        }
    }
}

int main(int argc, char **argv){
    // client <id_do_cliente> <FIFO_request> <FIFO_response> <FIFO_registo> [ficheiro_input]
    if (argc < 5 || argc > 6) {
        fprintf(stderr, "Usage: %s <client_id> <req_pipe> <resp_pipe> <server_pipe> [input_file]\n", argv[0]);
        return 1;
    }

    // converte o id do cliente (texto) para número
    char *end;
    errno = 0;
    unsigned long id = strtoul(argv[1], &end, 10);
    if (errno != 0 || *end != '\0' || id > UINT_MAX) {
        fprintf(stderr, "Invalid client id.\n");
        return 1;
    }
    unsigned int client_id = (unsigned int)id;

    // comandos vêm do ficheiro (se for dado) ou do stdin
    int input_fd = STDIN_FILENO;
    if (argc == 6) {
        input_fd = open(argv[5], O_RDONLY);
        if (input_fd == -1) {
            perror("open input file");
            return 1;
        }
    }

    if (cloudIst_connect(argv[2], argv[3], argv[4], client_id) != 0) {
        fprintf(stderr, "Failed to connect to the server.\n");
        if (input_fd != STDIN_FILENO) close(input_fd);
        return 1;
    }

    process_commands(input_fd);

    if (input_fd != STDIN_FILENO) close(input_fd);

    if (cloudIst_disconnect() != 0) {
        fprintf(stderr, "Failed to disconnect.\n");
        return 1;
    }

    return 0;
}
