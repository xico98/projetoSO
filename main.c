#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <pthread.h>
#include <sys/time.h>

#include "parser.h"
#include "datacenter.h"
#include "constants.h"
#include "filesystem.h"
#include "protocol.h"
#include "io.h"

typedef struct{
	unsigned int client_id;
	char req_path[MAX_PIPE_PATH];
	char resp_path[MAX_PIPE_PATH];
	pid_t client_pid;
} ConnectRequest;

typedef struct{
	ConnectRequest *requests;
	size_t capacity;
	size_t in;
	size_t out;
	size_t count;
	size_t free_slots;

	pthread_mutex_t mutex;
	pthread_cond_t not_full;
	pthread_cond_t not_empty;
} RequestBuffer;

/**
 * Envia ao cliente o byte result: 0 se ret == 0 (sucesso), 1 caso contrário.
 *
 * @return 0 em sucesso, -1 se não conseguiu escrever (cliente desapareceu).
 */
static int send_result(int resp_fd, int ret){
	char result = (ret == 0) ? 0 : 1;
	return write_all(resp_fd, &result, sizeof(result));
}

/**
 * Trata um pedido de define: lê os campos do pedido, define o tipo de VM
 * e responde com o result.
 *
 * @return 0 se a sessão pode continuar, -1 se o cliente desapareceu.
 */
static int handle_define(DataCenter *dc, int req_fd, int resp_fd){
	// id[40] | input_folder[1024] | exec_path[1024] | ram | disk | cpu
	VMType vm;

	if (read_all(req_fd, vm.id, MAX_STRING_SIZE) != 0 ||
	    read_all(req_fd, vm.input_folder, MAX_PATH_SIZE) != 0 ||
	    read_all(req_fd, vm.exec_path, MAX_PATH_SIZE) != 0 ||
	    read_all(req_fd, &vm.required.ram, sizeof(size_t)) != 0 ||
	    read_all(req_fd, &vm.required.disk, sizeof(size_t)) != 0 ||
	    read_all(req_fd, &vm.required.cpu, sizeof(double)) != 0) {
		return -1;
	}

	// garante que as strings terminam em '\0'
	vm.id[MAX_STRING_SIZE - 1] = '\0';
	vm.input_folder[MAX_PATH_SIZE - 1] = '\0';
	vm.exec_path[MAX_PATH_SIZE - 1] = '\0';

	int ret = datacenter_define_VM(dc, &vm);
	return send_result(resp_fd, ret);
}


/**
 * Trata um pedido de reserve: lê os campos do pedido, faz a reserva em nome
 * do cliente e responde com o result. Só é permitida uma reserva por sessão.
 *
 * @param reserved Flag da sessão: passa a 1 depois de uma reserva bem sucedida.
 *
 * @return 0 se a sessão pode continuar, -1 se o cliente desapareceu.
 */
static int handle_reserve(DataCenter *dc, int req_fd, int resp_fd,
                          unsigned int client_id, pid_t client_pid, int *reserved){
	// reservation_id[40] | items_count | {vm_type_id[40], amount, server_id}[items_count] | timeout
	Reservation res;
	memset(&res, 0, sizeof(res));

	if (read_all(req_fd, res.id, MAX_STRING_SIZE) != 0 ||
	    read_all(req_fd, &res.items_count, sizeof(size_t)) != 0) {
		return -1;
	}
	res.id[MAX_STRING_SIZE - 1] = '\0';

	if (res.items_count == 0 || res.items_count > MAX_RESERVATIONS_ITEMS) {
		// formato inválido: não sabemos quantos bytes ainda vêm, termina a sessão
		fprintf(stderr, "Invalid number of reservation items from client %u.\n", client_id);
		return -1;
	}

	for (size_t i = 0; i < res.items_count; i++) {
		ReservationItem *item = &res.items[i];
		if (read_all(req_fd, item->vm_type_id, MAX_STRING_SIZE) != 0 ||
		    read_all(req_fd, &item->amount, sizeof(size_t)) != 0 ||
		    read_all(req_fd, &item->server_id, sizeof(size_t)) != 0) {
			return -1;
		}
		item->vm_type_id[MAX_STRING_SIZE - 1] = '\0';
	}

	// o timeout vem no fim da mensagem
	if (read_all(req_fd, &res.timeout, sizeof(res.timeout)) != 0) {
		return -1;
	}

	res.client_id = client_id;
	res.client_pid = client_pid;      // para lhe enviar o SIGUSR1 se a reserva exceder o timeout
	res.client_connected = 1;

	int ret;
	if (*reserved) {
		fprintf(stderr, "Client %u already made a reservation in this session.\n", client_id);
		ret = 1;
	} else {
		ret = datacenter_reserve(dc, &res);
		if (ret == 0) {
			*reserved = 1;
		}
	}

	return send_result(resp_fd, ret);
}

/**
 * Trata um pedido de run: lê o id da reserva, executa-a e responde com o result.
 *
 * @return 0 se a sessão pode continuar, -1 se o cliente desapareceu.
 */
static int handle_run(DataCenter *dc, int req_fd, int resp_fd){
	// reservation_id[40]
	char id[MAX_STRING_SIZE];

	if (read_all(req_fd, id, MAX_STRING_SIZE) != 0) {
		return -1;
	}
	id[MAX_STRING_SIZE - 1] = '\0';

	int ret = datacenter_execute(dc, id);
	return send_result(resp_fd, ret);
}

/**
 * Trata um pedido de list: envia ao cliente todas as VMs alocadas nos servidores.
 *
 * @return 0 se a sessão pode continuar, -1 se o cliente desapareceu.
 */
static int handle_list(DataCenter *dc, int resp_fd){
	// resposta: result | num_vms | {vm_id[44], vm_type_id[40], client_id, server_id, state}[num_vms]
	size_t max = dc->num_servers * MAX_HOSTED_VMS;
	VMInfo *vms = malloc(max * sizeof(VMInfo));
	size_t num_vms = 0;

	int ret = 1;
	if (vms != NULL) {
		ret = datacenter_list_vms(dc, vms, max, &num_vms);
	}

	if (ret != 0) {
		// em erro, envia result = 1 e nenhuma VM
		num_vms = 0;
	}

	int failed = 0;
	if (send_result(resp_fd, ret) != 0 ||
	    write_all(resp_fd, &num_vms, sizeof(num_vms)) != 0) {
		failed = 1;
	}

	for (size_t i = 0; i < num_vms && !failed; i++) {
		VMInfo *vm = &vms[i];
		if (write_all(resp_fd, vm->vm_id, MAX_VM_ID_STRING) != 0 ||
		    write_all(resp_fd, vm->vm_type_id, MAX_STRING_SIZE) != 0 ||
		    write_all(resp_fd, &vm->client_id, sizeof(int)) != 0 ||
		    write_all(resp_fd, &vm->server_id, sizeof(size_t)) != 0 ||
		    write_all(resp_fd, &vm->state, sizeof(char)) != 0) {
			failed = 1;
		}
	}

	free(vms);
	return failed ? -1 : 0;
}

/**
 * Serve uma sessão de um cliente: abre os FIFOs do cliente, responde ao
 * connect e trata os pedidos até ao disconnect ou até o cliente fechar os pipes.
 */
static void serve_session(DataCenter *dc, const char *req_path, const char *resp_path,
                          unsigned int client_id, pid_t client_pid){
	// mesma ordem que o cliente: primeiro pedidos, depois respostas
	int req_fd = open(req_path, O_RDONLY);
	if (req_fd == -1) {
		perror("open req pipe");
		return;
	}

	int resp_fd = open(resp_path, O_WRONLY);
	if (resp_fd == -1) {
		perror("open resp pipe");
		close(req_fd);
		return;
	}

	// resposta ao connect: result | num_servers | ram | disk | cpus
	char result = 0;
	size_t num_servers = dc->num_servers;
	size_t ram = dc->servers[0].total.ram;
	size_t disk = dc->servers[0].total.disk;
	double cpus = dc->servers[0].total.cpu;

	if (write_all(resp_fd, &result, sizeof(result)) != 0 ||
	    write_all(resp_fd, &num_servers, sizeof(num_servers)) != 0 ||
	    write_all(resp_fd, &ram, sizeof(ram)) != 0 ||
	    write_all(resp_fd, &disk, sizeof(disk)) != 0 ||
	    write_all(resp_fd, &cpus, sizeof(cpus)) != 0) {
		fprintf(stderr, "Failed to answer connect of client %u.\n", client_id);
		close(req_fd);
		close(resp_fd);
		return;
	}

	printf("Client %u connected.\n", client_id);

	int reserved = 0;   // só é possível fazer uma reserva por sessão

	// ciclo de pedidos da sessão
	int active = 1;
	while (active) {
		char op;
		if (read_all(req_fd, &op, sizeof(op)) != 0) {
			// EOF ou erro: o cliente fechou os pipes (ou morreu)
			break;
		}

		switch (op) {
			case OP_DISCONNECT:
				active = 0;
				break;

			case OP_DEFINE:
				if (handle_define(dc, req_fd, resp_fd) != 0) {
					active = 0;
				}
				break;

			case OP_RESERVE:
				if (handle_reserve(dc, req_fd, resp_fd, client_id, client_pid, &reserved) != 0) {
					active = 0;
				}
				break;

			case OP_RUN:
				if (handle_run(dc, req_fd, resp_fd) != 0) {
					active = 0;
				}
				break;

			case OP_LIST:
				if (handle_list(dc, resp_fd) != 0) {
					active = 0;
				}
				break;

			default:
				fprintf(stderr, "Unknown op code %d from client %u.\n", op, client_id);
				active = 0;
				break;
		}
	}

	// apaga as reservas do cliente que não estão em execução
	datacenter_client_disconnect(dc, client_id);

	printf("Client %u disconnected.\n", client_id);
	close(req_fd);
	close(resp_fd);
}

/**
 * Insere um pedido de connect no buffer (tarefa anfitriã).
 * Bloqueia enquanto já houver max_clients sessões ativas ou em espera.
 */
static void buffer_put(RequestBuffer *buf, ConnectRequest req){
	pthread_mutex_lock(&buf->mutex);

	while (buf->free_slots == 0) {
		pthread_cond_wait(&buf->not_full, &buf->mutex);
	}

	buf->requests[buf->in] = req;
	buf->in = (buf->in + 1) % buf->capacity;
	buf->count++;
	buf->free_slots--;

	pthread_cond_signal(&buf->not_empty);   // acorda uma trabalhadora
	pthread_mutex_unlock(&buf->mutex);      // liberta o mutex
}

/**
 * Retira um pedido de connect do buffer (tarefas trabalhadoras).
 * Bloqueia enquanto o buffer estiver vazio.
 */
static ConnectRequest buffer_get(RequestBuffer *buf){
	pthread_mutex_lock(&buf->mutex);

	while (buf->count == 0) {
		pthread_cond_wait(&buf->not_empty, &buf->mutex);
	}

	ConnectRequest req = buf->requests[buf->out];
	buf->out = (buf->out + 1) % buf->capacity;
	buf->count--;

	pthread_mutex_unlock(&buf->mutex);
	return req;
}

/**
 * Chamada por uma trabalhadora quando a sessão do seu cliente termina:
 * liberta um lugar e acorda a tarefa anfitriã, se estiver bloqueada.
 */
static void buffer_session_ended(RequestBuffer *buf){
	pthread_mutex_lock(&buf->mutex);
	buf->free_slots++;
	pthread_cond_signal(&buf->not_full);
	pthread_mutex_unlock(&buf->mutex);
}

/* ---------------- Duração máxima das reservas ---------------- */

#define TIMER_INTERVAL_MS 100   // de quanto em quanto tempo é gerado um SIGALRM

// posto a 1 pelo signal handler; volatile sig_atomic_t é o tipo seguro para isto
static volatile sig_atomic_t alarm_received = 0;

/**
 * Signal handler do SIGALRM. Só usa operações async-signal-safe:
 * marca que o alarme chegou; o trabalho é feito pela tarefa monitor.
 */
static void alarm_handler(int sig){
	(void)sig;
	alarm_received = 1;
}

/**
 * Tarefa monitor: é a única que desbloqueia o SIGALRM (durante o sigsuspend),
 * por isso o handler corre sempre nesta tarefa. A cada alarme recolhe as VMs
 * que já terminaram.
 */
static void *timeout_monitor(void *arg){
	DataCenter *dc = (DataCenter *)arg;

	// máscara usada durante a espera: a atual, mas com o SIGALRM desbloqueado
	sigset_t wait_mask;
	pthread_sigmask(SIG_BLOCK, NULL, &wait_mask);
	sigdelset(&wait_mask, SIGALRM);

	while (1) {
		sigsuspend(&wait_mask);   // dorme até chegar um sinal (o SIGALRM)

		if (alarm_received) {
			alarm_received = 0;
			datacenter_check_timeouts(dc);   // timeouts + recolhe as VMs que terminaram
		}
	}

	return NULL;
}

/**
 * Prepara o SIGALRM: bloqueia-o nesta tarefa (as tarefas criadas a seguir
 * herdam a máscara), instala o handler, lança a tarefa monitor e arma um
 * temporizador periódico.
 *
 * @return 0 em sucesso, 1 em erro.
 */
static int start_timeout_monitor(DataCenter *dc){
	// 1. bloqueia o SIGALRM (todas as tarefas criadas depois herdam isto)
	sigset_t alarm_set;
	sigemptyset(&alarm_set);
	sigaddset(&alarm_set, SIGALRM);
	if (pthread_sigmask(SIG_BLOCK, &alarm_set, NULL) != 0) {
		return 1;
	}

	// 2. instala o signal handler
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = alarm_handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_RESTART;
	if (sigaction(SIGALRM, &sa, NULL) == -1) {
		perror("sigaction SIGALRM");
		return 1;
	}

	// 3. lança a tarefa monitor
	pthread_t tid;
	if (pthread_create(&tid, NULL, timeout_monitor, dc) != 0) {
		return 1;
	}
	pthread_detach(tid);

	// 4. temporizador: um SIGALRM a cada TIMER_INTERVAL_MS
	struct itimerval timer;
	timer.it_interval.tv_sec = 0;
	timer.it_interval.tv_usec = TIMER_INTERVAL_MS * 1000;
	timer.it_value = timer.it_interval;   // primeiro alarme ao fim do mesmo intervalo
	if (setitimer(ITIMER_REAL, &timer, NULL) == -1) {
		perror("setitimer");
		return 1;
	}

	return 0;
}

/**
 * Argumentos das tarefas trabalhadoras.
 */
typedef struct{
	DataCenter *dc;
	RequestBuffer *buf;
} WorkerArgs;

/**
 * Tarefa trabalhadora: retira pedidos de connect do buffer e serve a
 * sessão de cada cliente, um de cada vez.
 */
static void *worker(void *arg){
	WorkerArgs *w = (WorkerArgs *)arg;

	while (1) {
		ConnectRequest req = buffer_get(w->buf);
		serve_session(w->dc, req.req_path, req.resp_path, req.client_id, req.client_pid);
		buffer_session_ended(w->buf);
	}

	return NULL;
}

int main(int argc, char **argv){
	// cloudIST <SERVERS> <RAM> <DISK> <CPU> <cores-locais> <max_clients> <FIFO_registo>
	if (argc != 8) {
		fprintf(stderr, "Usage: %s <servers> <ram> <disk> <cpus> <selected_cpus> <max_clients> <register_pipe>\n", argv[0]);
		return 1;
	}

	DataCenter dc;
	if (datacenter_init(&dc) != 0) {
		return 1;
	}

	size_t servers;
	size_t ram;
	size_t disk;
	double cpu;
	size_t selected_cpus;
	size_t max_clients;
	const char *register_path = argv[7];

	if (parse_size_t_arg(argv[1], &servers) != 0 ||
	    parse_size_t_arg(argv[2], &ram) != 0 ||
	    parse_size_t_arg(argv[3], &disk) != 0 ||
	    parse_double_arg(argv[4], &cpu) != 0 ||
	    parse_size_t_arg(argv[5], &selected_cpus) != 0 ||
	    parse_size_t_arg(argv[6], &max_clients) != 0) {
		fprintf(stderr, "Invalid command line arguments.\n");
		return 1;
	}

	if (max_clients == 0) {
		fprintf(stderr, "max_clients must be greater than 0.\n");
		return 1;
	}

	Resources resources = {
		.ram = ram,
		.disk = disk,
		.cpu = cpu
	};

	if (datacenter_configure(&dc, servers, &resources) != 0) {
		fprintf(stderr, "Failed to configure Data Center.\n");
		return 1;
	}

	dc.selected_cpus = selected_cpus;

	// se um cliente morrer, write() devolve erro (EPIPE) em vez de matar o servidor
	signal(SIGPIPE, SIG_IGN);

	// tarefa monitor + SIGALRM periódico. Tem de ser ANTES de criar
	// as trabalhadoras, para que todas herdem o SIGALRM bloqueado.
	if (start_timeout_monitor(&dc) != 0) {
		fprintf(stderr, "Failed to start timeout monitor.\n");
		datacenter_destroy(&dc);
		return 1;
	}

	// buffer produtor-consumidor (tarefa anfitriã -> tarefas trabalhadoras)
	RequestBuffer buf;
	buf.requests = malloc(max_clients * sizeof(ConnectRequest));
	if (buf.requests == NULL) {
		fprintf(stderr, "Failed to allocate request buffer.\n");
		datacenter_destroy(&dc);
		return 1;
	}
	buf.capacity = max_clients;
	buf.in = 0;
	buf.out = 0;
	buf.count = 0;
	buf.free_slots = max_clients;
	pthread_mutex_init(&buf.mutex, NULL);
	pthread_cond_init(&buf.not_full, NULL);
	pthread_cond_init(&buf.not_empty, NULL);

	// cria as max_clients tarefas trabalhadoras
	WorkerArgs wargs = { .dc = &dc, .buf = &buf };
	for (size_t i = 0; i < max_clients; i++) {
		pthread_t tid;
		if (pthread_create(&tid, NULL, worker, &wargs) != 0) {
			fprintf(stderr, "Failed to create worker thread.\n");
			return 1;
		}
		pthread_detach(tid);   // as trabalhadoras correm até o servidor terminar
	}

	// cria o FIFO de registo
	unlink(register_path);
	if (mkfifo(register_path, 0640) == -1) {
		perror("mkfifo register pipe");
		datacenter_destroy(&dc);
		return 1;
	}

	// abre para leitura (bloqueia até aparecer o primeiro cliente)
	int register_fd = open(register_path, O_RDONLY);
	if (register_fd == -1) {
		perror("open register pipe");
		unlink(register_path);
		datacenter_destroy(&dc);
		return 1;
	}

	// abre também para escrita, só para o read nunca dar EOF quando não há clientes
	int dummy_fd = open(register_path, O_WRONLY);
	if (dummy_fd == -1) {
		perror("open register pipe (dummy)");
		close(register_fd);
		unlink(register_path);
		datacenter_destroy(&dc);
		return 1;
	}

	// tarefa anfitriã: recebe pedidos de connect e mete-os no buffer
	while (1) {
		char op;
		if (read_all(register_fd, &op, sizeof(op)) != 0) {
			break;
		}

		if (op != OP_CONNECT) {
			fprintf(stderr, "Unexpected op code %d on register pipe.\n", op);
			continue;
		}

		// resto do pedido: req_path[40] | resp_path[40] | client_id | client_pid
		char req_path[MAX_PIPE_PATH];
		char resp_path[MAX_PIPE_PATH];
		unsigned int client_id;
		int client_pid;

		if (read_all(register_fd, req_path, MAX_PIPE_PATH) != 0 ||
		    read_all(register_fd, resp_path, MAX_PIPE_PATH) != 0 ||
		    read_all(register_fd, &client_id, sizeof(client_id)) != 0 ||
		    read_all(register_fd, &client_pid, sizeof(client_pid)) != 0) {
			fprintf(stderr, "Failed to read connect request.\n");
			break;
		}

		// garante que as strings terminam em '\0'
		req_path[MAX_PIPE_PATH - 1] = '\0';
		resp_path[MAX_PIPE_PATH - 1] = '\0';

		// entrega o pedido a uma trabalhadora (bloqueia se já houver max_clients sessões)
		ConnectRequest req;
		memset(&req, 0, sizeof(req));
		req.client_id = client_id;
		req.client_pid = (pid_t)client_pid;
		memcpy(req.req_path, req_path, MAX_PIPE_PATH);
		memcpy(req.resp_path, resp_path, MAX_PIPE_PATH);
		buffer_put(&buf, req);
	}

	close(dummy_fd);
	close(register_fd);
	unlink(register_path);
	free(buf.requests);
	datacenter_destroy(&dc);
	return 0;
}
