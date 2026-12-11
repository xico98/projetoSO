#ifndef DATACENTER__H
#define DATACENTER__H

#include <stdio.h>
#include <sys/types.h>
#include <pthread.h>
#include <time.h>

#include "resources.h"
#include "constants.h"
#include "filesystem.h"

typedef struct VMType{
  char id[MAX_STRING_SIZE];        // Id of VM type. eg: "V1"
  char input_folder[MAX_PATH_SIZE];  // Folder with input for executable
  char exec_path[MAX_PATH_SIZE];     // Path for executable
  Resources required;
} VMType;

typedef enum {
  VM_STATE_RESERVED,   // placed on a Server, process not started yet (waiting for 'A' command)
  VM_STATE_RUNNING,    // process launched (fork()/exec() called), `pid` is valid
  VM_STATE_TERMINATED  // wait() called, process finished
} VMState;

typedef struct Server Server;

typedef struct VM {
  char id[MAX_VM_ID_STRING]; // VM id. eg: "R1_V1_1"
  VMType *type;   // VM type.
  Server *server; // Server where the VM is placed.
  pid_t pid;      // PID of executable file.
  unsigned int client_id; // Client that reserved this VM.
  VMState state;  // State of the VM.
  char dir[MAX_PATH_SIZE]; // Working directory of the VM
} VM;

typedef struct Server {
	size_t id;		     // Server ID (1, 2, 3, ...)
	Resources total;     // Resources that Server has.
	Resources available; // Resources still available.

	VM *hosted_vms[MAX_HOSTED_VMS];
    size_t num_hosted_vms;
} Server;

typedef enum {
    RES_STATE_PENDING,   // Reserved via 'R', waiting for 'A'
    RES_STATE_RUNNING,   // 'A' was called
    RES_STATE_FINISHED   // All VMs in this reservation have terminated
} ReservationState;

typedef struct ReservationPair {
    char vm_type_id[MAX_STRING_SIZE]; // VM type. e.g: "V1"       
    size_t amount;                    // Amount of VMs with the given type being reserved.
    size_t server_id;                 // Server where each VM will be running on.

    VMType *vm_type;                   // Used for search optimization.
} ReservationItem;

typedef struct Reservation {
	char id[MAX_STRING_SIZE];                       // id of reservation.

	ReservationItem items[MAX_RESERVATIONS_ITEMS];  // List of reservations items 
    size_t items_count;

	VM *vms[MAX_RESERVATION_VMS];                   // List of VMs in this reservation.
	size_t num_vms;                                 // Number of VMs in this reservation.
	ReservationState state;                         // State of the reservation.
	unsigned int client_id;                         // Client that made the reservation.

	// duração máxima da reserva
	unsigned int timeout;                           // Máximo de segundos a executar (0 = sem limite).
	pid_t client_pid;                               // PID do cliente, para lhe enviar o SIGUSR1.
	int client_connected;                           // 1 enquanto a sessão do cliente estiver ativa.
	struct timespec start_time;                     // Quando a reserva começou a executar (comando A).
	int term_sent;                                  // 1 depois de enviado o SIGTERM às VMs.
	struct timespec term_time;                      // Quando foi enviado o SIGTERM.
	int kill_sent;                                  // 1 depois de enviado o SIGKILL às VMs.
} Reservation;

typedef struct DataCenter {
	Server *servers;			     // List of Servers.
	size_t num_servers;              // Number of Servers.

	VMType vm_types[MAX_VM_TYPES];
    size_t num_vm_types;

	Reservation reservations[MAX_RESERVATIONS];
    size_t num_reservations;

	int configured;		      // Wheter the datacenter is configured or not.

    double total_cpu;
    size_t selected_cpus; // Local CPU cores selected for CloudIST
    pthread_mutex_t lock; // Protects all mutable state of Data Center
} DataCenter;

/**
 * Initializes a Data Center.
 *
 * @param dc DataCenter being initialized.
 *
 * @return 0 on success.
 * @return 1 on error (e.g. failed to initialize the lock)
 */
int datacenter_init(DataCenter *dc);

/**
 * Destroys a Data Center.
 *
 * @param dc DatacCenter being destroyed.
 */
void datacenter_destroy(DataCenter *dc);

/**
 * Configures a given Data Center.
 *
 * @param dc Pointer to Datacenter being configured.
 * @param resources Pointer to resources of every PC on the Datacenter.
 *
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_configure(DataCenter *dc, size_t num_pcs, Resources *resources);

/**
 * Defines a VM for the Data Center
 *
 * @param dc Pointer to a Data Center.
 * @param type Pointer to VM type.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_define_VM(DataCenter *dc, struct VMType *type);

/**
 * Reserves a set of VMs for a given reservation.
 *
 * @param dc Pointer to a Data Center.
 * @param reservation Pointer to a Reservation.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_reserve(DataCenter *dc, Reservation *reservation);

/**
 * Lists the current state of the Data Center.
 *
 * @param dc Pointer to a Data Center.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_list(DataCenter *dc);

/**
 * Executes a reservation, launching the VMs.
 *
 * @param dc Pointer to a Data Center.
 * @param reservation_id ID of the reservation to execute.
 * 
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_execute(DataCenter *dc, const char *reservation_id);

/**
 * Executes a delay command.
 * 
 * @param delay_ms Delay in ms.
 */
void datacenter_wait(unsigned int delay_ms);

/**
 * Collects finished VMs and removes completed reservations.
 *
 * @param dc Pointer to a Data Center.
 *
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_finished(DataCenter *dc);

/**
 * Information about one VM, as sent to clients by the list operation.
 */
typedef struct VMInfo {
  char vm_id[MAX_VM_ID_STRING];       // e.g. "R1_1"
  char vm_type_id[MAX_STRING_SIZE];   // e.g. "V1"
  int client_id;                      // Client that reserved the VM.
  size_t server_id;                   // Server hosting the VM.
  char state;                         // VMState stored in one byte.
} VMInfo;

/**
 * Collects every VM hosted on the Data Center servers (running or not).
 *
 * @param dc Pointer to a Data Center.
 * @param out Array where the VMs are stored.
 * @param max Capacity of out.
 * @param count Where the number of VMs stored is written.
 *
 * @return 0 on success.
 * @return 1 on error.
 */
int datacenter_list_vms(DataCenter *dc, VMInfo *out, size_t max, size_t *count);

/**
 * Removes all information of a client whose session ended: reservations that
 * are not running are destroyed; running reservations are kept.
 *
 * @param dc Pointer to a Data Center.
 * @param client_id Id of the client whose session ended.
 */
void datacenter_client_disconnect(DataCenter *dc, unsigned int client_id);

/**
 * Garante a duração máxima das reservas em execução.
 * Envia SIGTERM às VMs das reservas cujo TIMEOUT foi ultrapassado, SIGKILL se
 * 2 segundos depois ainda não tiverem terminado, recolhe as VMs que terminaram
 * e envia SIGUSR1 ao cliente de uma reserva terminada por timeout.
 * Chamada periodicamente pela tarefa monitor (SIGALRM).
 *
 * @param dc Pointer to a Data Center.
 */
void datacenter_check_timeouts(DataCenter *dc);

#endif // DATACENTER__H