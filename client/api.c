#include "api.h"
#include "../protocol.h"
#include "../io.h"

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

static int req_fd = -1;
static int resp_fd = -1;
static char req_path[MAX_PIPE_PATH];  
static char resp_path[MAX_PIPE_PATH];

int cloudIst_connect(char const *req_pipe_path, char const *resp_pipe_path, char const *server_pipe_path, unsigned int client_id){
    // guarda os caminhos
    strncpy(req_path, req_pipe_path, sizeof(req_path) - 1);
    req_path[sizeof(req_path) - 1] = '\0';

    strncpy(resp_path, resp_pipe_path, sizeof(resp_path) - 1);
    resp_path[sizeof(resp_path) - 1] = '\0';

    // apaga FIFOs antigos
    unlink(req_path);
    unlink(resp_path);

    // cria os dois FIFOs
    if (mkfifo(req_path, 0640) == -1){
        perror("mkfifo");     // mostra o motivo do erro
        return 1;
    }

    if (mkfifo(resp_path, 0640) == -1){
        perror("mkfifo");
        unlink(req_path); // apaga o primeiro FIFO, que já foi criado.
        return 1;
    }

    // monta a mensagem: OP_CODE | req_path | resp_path | client_id | client_pid
    char msg[1 + MAX_PIPE_PATH + MAX_PIPE_PATH + sizeof(unsigned int) + sizeof(int)];
    memset(msg, 0, sizeof(msg));   // tudo a zeros (os '\0' de preenchimento)
    size_t pos = 0;

    msg[pos] = OP_CONNECT;   // (char) OP_CODE=1
    pos += 1;

    memcpy(msg + pos, req_path, MAX_PIPE_PATH);  // (char[40]) req_path
    pos += MAX_PIPE_PATH;

    memcpy(msg + pos, resp_path, MAX_PIPE_PATH);   // (char[40]) resp_path
    pos += MAX_PIPE_PATH;

    memcpy(msg + pos, &client_id, sizeof(client_id));  // (unsigned int) client_id
    pos += sizeof(client_id);

    int client_pid = (int)getpid();
    memcpy(msg + pos, &client_pid, sizeof(client_pid)); // (int) client_pid
    pos += sizeof(client_pid);

    // abre o FIFO de registo do servidor, só para escrita
    int server_fd = open(server_pipe_path, O_WRONLY);
    if (server_fd == -1) {
        perror("open server pipe");
        unlink(req_path);
        unlink(resp_path);
        return 1;
    }

    // envia o pedido do connect
    if (write_all(server_fd, msg, pos) == -1) {
        perror("write connect");
        close(server_fd);
        unlink(req_path);
        unlink(resp_path);
        return 1;
    }

    close(server_fd);

    // abre os FIFOs da sessão (mesma ordem que o servidor: pedidos, depois respostas)
    req_fd = open(req_path, O_WRONLY);
    if (req_fd == -1) {
        perror("open req pipe");
        unlink(req_path);
        unlink(resp_path);
        return 1;
    }

    resp_fd = open(resp_path, O_RDONLY);
    if (resp_fd == -1) {   // abre o FIFO de respostas
        perror("open resp pipe");  
        close(req_fd);
        unlink(req_path);
        unlink(resp_path);
        return 1;
    }

    // lê a resposta: result | num_servers | ram | disk | cpus
    char result;
    size_t num_servers, ram, disk;
    double cpus;

    if (read_all(resp_fd, &result, sizeof(result)) != 0 ||
        read_all(resp_fd, &num_servers, sizeof(num_servers)) != 0 ||
        read_all(resp_fd, &ram, sizeof(ram)) != 0 ||
        read_all(resp_fd, &disk, sizeof(disk)) != 0 ||
        read_all(resp_fd, &cpus, sizeof(cpus)) != 0) {
        fprintf(stderr, "Failed to read connect response.\n");
        close(req_fd);
        close(resp_fd);
        unlink(req_path);
        unlink(resp_path);
        return 1;
    }

    // o servidor recusou a ligação
    if (result != 0) {
        fprintf(stderr, "Server refused the connection.\n");
        close(req_fd);
        close(resp_fd);
        unlink(req_path);
        unlink(resp_path);
        return 1;
    }

    printf("Connected to CloudIST: %zu servers | %zu GB RAM | %zu GB Disk | %.2f vCPUs\n",
           num_servers, ram, disk, cpus);
    return 0;
}

int cloudIst_disconnect(void){
    int ret = 0;

    // envia o pedido de desconexão: (char) OP_CODE=2
    char op = OP_DISCONNECT;
    if (write_all(req_fd, &op, sizeof(op)) == -1) {
        perror("write disconnect");
        ret = 1;    // guarda o erro, mas continua a limpar
    }

    // fecha os FIFOs da sessão
    close(req_fd);
    close(resp_fd);
    req_fd = -1;
    resp_fd = -1;

    // apaga os FIFOs do cliente
    unlink(req_path);
    unlink(resp_path);

    return ret;
}

/**
 * Lê o byte result da resposta do servidor.
 *
 * @return 0 se o servidor respondeu sucesso, 1 em caso contrário.
 */
static int receive_result(void){
    char result;
    if (read_all(resp_fd, &result, sizeof(result)) != 0) {
        fprintf(stderr, "Failed to read server response.\n");
        return 1;
    }
    return result == 0 ? 0 : 1;
}

int cloudIst_define(VMType vm_type){
    // OP_CODE | id[40] | input_folder[1024] | exec_path[1024] | ram | disk | cpu
    char msg[1 + MAX_STRING_SIZE + MAX_PATH_SIZE + MAX_PATH_SIZE
             + sizeof(size_t) + sizeof(size_t) + sizeof(double)];
    memset(msg, 0, sizeof(msg));   // os bytes que sobram nas strings ficam '\0'
    size_t pos = 0;

    msg[pos] = OP_DEFINE;
    pos += 1;

    strncpy(msg + pos, vm_type.id, MAX_STRING_SIZE - 1);
    pos += MAX_STRING_SIZE;

    strncpy(msg + pos, vm_type.input_folder, MAX_PATH_SIZE - 1);
    pos += MAX_PATH_SIZE;

    strncpy(msg + pos, vm_type.exec_path, MAX_PATH_SIZE - 1);
    pos += MAX_PATH_SIZE;

    memcpy(msg + pos, &vm_type.required.ram, sizeof(size_t));
    pos += sizeof(size_t);

    memcpy(msg + pos, &vm_type.required.disk, sizeof(size_t));
    pos += sizeof(size_t);

    memcpy(msg + pos, &vm_type.required.cpu, sizeof(double));
    pos += sizeof(double);

    if (write_all(req_fd, msg, pos) == -1) {
        perror("write define");
        return 1;
    }

    return receive_result();
}

int cloudIst_reserve(Reservation reservation){
    // OP_CODE | reservation_id[40] | items_count | {vm_type_id[40], amount, server_id}[items_count] | timeout
    char msg[1 + MAX_STRING_SIZE + sizeof(size_t)
             + MAX_RESERVATIONS_ITEMS * (MAX_STRING_SIZE + sizeof(size_t) + sizeof(size_t))
             + sizeof(unsigned int)];   // + timeout
    memset(msg, 0, sizeof(msg));
    size_t pos = 0;

    if (reservation.items_count == 0 || reservation.items_count > MAX_RESERVATIONS_ITEMS) {
        fprintf(stderr, "Invalid number of reservation items.\n");
        return 1;
    }

    msg[pos] = OP_RESERVE;
    pos += 1;

    strncpy(msg + pos, reservation.id, MAX_STRING_SIZE - 1);
    pos += MAX_STRING_SIZE;

    memcpy(msg + pos, &reservation.items_count, sizeof(size_t));
    pos += sizeof(size_t);

    for (size_t i = 0; i < reservation.items_count; i++) {
        ReservationItem *item = &reservation.items[i];

        strncpy(msg + pos, item->vm_type_id, MAX_STRING_SIZE - 1);
        pos += MAX_STRING_SIZE;

        memcpy(msg + pos, &item->amount, sizeof(size_t));
        pos += sizeof(size_t);

        memcpy(msg + pos, &item->server_id, sizeof(size_t));
        pos += sizeof(size_t);
    }

    // duração máxima da reserva, em segundos (0 = sem limite)
    memcpy(msg + pos, &reservation.timeout, sizeof(unsigned int));   // (unsigned int) timeout
    pos += sizeof(unsigned int);

    if (write_all(req_fd, msg, pos) == -1) {
        perror("write reserve");
        return 1;
    }

    return receive_result();
}

int cloudIst_run(char* reservation_id){
    // OP_CODE | reservation_id[40]
    char msg[1 + MAX_STRING_SIZE];
    memset(msg, 0, sizeof(msg));

    msg[0] = OP_RUN;
    strncpy(msg + 1, reservation_id, MAX_STRING_SIZE - 1);

    if (write_all(req_fd, msg, sizeof(msg)) == -1) {
        perror("write run");
        return 1;
    }

    return receive_result();
}

/**
 * Converte o estado de uma VM (byte recebido do servidor) em texto.
 */
static const char *state_to_string(char state){
    switch (state) {
        case 0:  return "RESERVED";
        case 1:  return "RUNNING";
        case 2:  return "TERMINATED";
        default: return "UNKNOWN";
    }
}

int cloudIst_list_vms(void){
    // pedido: OP_CODE
    char op = OP_LIST;
    if (write_all(req_fd, &op, sizeof(op)) == -1) {
        perror("write list");
        return 1;
    }

    // resposta: result | num_vms | {vm_id[44], vm_type_id[40], client_id, server_id, state}[num_vms]
    char result;
    size_t num_vms;

    if (read_all(resp_fd, &result, sizeof(result)) != 0 ||
        read_all(resp_fd, &num_vms, sizeof(num_vms)) != 0) {
        fprintf(stderr, "Failed to read list response.\n");
        return 1;
    }

    printf("=================================== VM LIST ===================================\n");
    printf(" %-20s | %-12s | %-6s | %-6s | %s\n", "VM ID", "Type", "Client", "Server", "State");
    printf("-------------------------------------------------------------------------------\n");

    for (size_t i = 0; i < num_vms; i++) {
        char vm_id[MAX_VM_ID_STRING];
        char vm_type_id[MAX_STRING_SIZE];
        int client_id;
        size_t server_id;
        char state;

        if (read_all(resp_fd, vm_id, sizeof(vm_id)) != 0 ||
            read_all(resp_fd, vm_type_id, sizeof(vm_type_id)) != 0 ||
            read_all(resp_fd, &client_id, sizeof(client_id)) != 0 ||
            read_all(resp_fd, &server_id, sizeof(server_id)) != 0 ||
            read_all(resp_fd, &state, sizeof(state)) != 0) {
            fprintf(stderr, "Failed to read list response.\n");
            return 1;
        }

        vm_id[sizeof(vm_id) - 1] = '\0';
        vm_type_id[sizeof(vm_type_id) - 1] = '\0';

        printf(" %-20s | %-12s | %-6d | %-6zu | %s\n",
               vm_id, vm_type_id, client_id, server_id, state_to_string(state));
    }

    if (num_vms == 0) {
        printf(" (None)\n");
    }
    printf("===============================================================================\n");

    return result == 0 ? 0 : 1;
}
