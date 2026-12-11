#include "datacenter_utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <signal.h>
#include <math.h>

VMType *VMType_exists(DataCenter *dc, const char* type_id){
	for(size_t i = 0; i < dc->num_vm_types; i++){
		if(strncmp(type_id, dc->vm_types[i].id, MAX_STRING_SIZE) == 0){
			return &dc->vm_types[i];
		}
	}
	return NULL;
}

/**
 * Checks if a reservation with the given id already exists in the Data Center.
 * 
 * @param dc Pointer to Data Center.
 * @param reservation_id Id of the reservation being checked.
 * 
 * @return 1 if the reservation exists.
 * @return 0 if the reservation does not exist.
 */	
static int reservation_exists(DataCenter *dc, const char* reservation_id){
	for(size_t i = 0; i < dc->num_reservations; i++){
		if(strncmp(reservation_id, dc->reservations[i].id, MAX_STRING_SIZE) == 0){
			return 1;
		}
	}
	return 0;
}

int reservation_validate(DataCenter *dc, Reservation *reservation) {
	if(reservation_exists(dc, reservation->id)){
		fprintf(stderr, "Reservation with id %s already exists.\n", reservation->id);
		return 1;
	}

	Resources available[dc->num_servers];
	size_t hosted_count[dc->num_servers];
	size_t vms_count = 0;

	/* Copy current server resources and hosted_vms so we can simulate the allocation. */
	for (size_t i = 0; i < dc->num_servers; i++) {
		available[i] = dc->servers[i].available;
		hosted_count[i] = dc->servers[i].num_hosted_vms;
	}

	for (size_t i = 0; i < reservation->items_count; i++) {
		ReservationItem *item = &reservation->items[i];

		if (item->amount == 0) {
			fprintf(stderr, "Reservation item must request at least one VM.\n");
			return 1;
		}

		VMType *vm_type = VMType_exists(dc, item->vm_type_id);

		if(vm_type == NULL){
			fprintf(stderr, "VM of type %s does not exist\n", item->vm_type_id);
			return 1;
		}

		if (item->server_id == 0 || item->server_id > dc->num_servers) {
			fprintf(stderr, "Invalid server in reservation.\n");
			return 1;
		}

		for (size_t j = 0; j < item->amount; j++) {
			if(vms_count >= MAX_RESERVATION_VMS){
				fprintf(stderr, "Reached max of VMS for a reservation.\n");
				return 1;
			}
			
			if (hosted_count[item->server_id - 1] >= MAX_HOSTED_VMS) {
        fprintf(stderr,
                "Server \"%zu\" reached the maximum number of hosted VMs.\n",
                item->server_id);
        return 1;
    	}

			if (!resources_can_fit(available[item->server_id-1], vm_type->required)) {
				fprintf(stderr, "Server \"%zu\" does not have enough resources.\n", item->server_id);
				return 1;
			}

			resources_sub(&available[item->server_id-1], vm_type->required);
			hosted_count[item->server_id-1]++;
			vms_count++; // One VM "reserved"
		}

		// Attach vm_type to item for later use.
		item->vm_type = vm_type;
	}

	return 0;
}

/**
 * Rolls back the changes made by a reservation operation.
 * 
 * @param reservation Pointer to the reservation being rolled back.
 * @param initial_vms Number of VMs that existed before the operation.
 */
static void reservation_rollback(Reservation *reservation, size_t initial_vms){
	while (reservation->num_vms > initial_vms) {
		VM *vm = reservation->vms[reservation->num_vms - 1];

		Server *server = vm->server;

		// Restore resources
		resources_add(&server->available, vm->type->required);

		// Remove VM from server hosted list
		server->num_hosted_vms--;

		server->hosted_vms[server->num_hosted_vms] = NULL;

		// Remove VM from reservation
		reservation->num_vms--;

		reservation->vms[reservation->num_vms] = NULL;

		free(vm);
	}
}

int reservation_commit(DataCenter *dc, Reservation *reservation){
	// Keep track of how many vms existed before.
	size_t initial_vms = reservation->num_vms;

	for (size_t i = 0; i < reservation->items_count; i++) {
		ReservationItem *item = &reservation->items[i];
		Server *server = &dc->servers[item->server_id - 1];

		for (size_t j = 0; j < item->amount; j++) {
			VM *new_vm = calloc(1, sizeof(VM));
			if (new_vm == NULL) {
				fprintf(stderr, "Failed to allocate VM.\n");
				reservation_rollback(reservation, initial_vms);
				return 1;
			}

			snprintf(new_vm->id,
				MAX_VM_ID_STRING,
				"%s_%zu",
				reservation->id,
				reservation->num_vms + 1
			);

			new_vm->type = item->vm_type;
			new_vm->server = server;
			new_vm->state = VM_STATE_RESERVED;
			new_vm->client_id = reservation->client_id;

			resources_sub(&server->available, item->vm_type->required);

			server->hosted_vms[server->num_hosted_vms++] = new_vm;
			reservation->vms[reservation->num_vms++] = new_vm;
		}
	}

	reservation->state = RES_STATE_PENDING;

	return 0;
}

Reservation *find_pending_reservation(DataCenter *dc, const char *reservation_id) {
	Reservation *res = NULL;

	for (size_t i = 0; i < dc->num_reservations; i++) {
		if (strcmp(dc->reservations[i].id, reservation_id) == 0) {
			res = &dc->reservations[i];
			break;
		}
	}

	if (!res) {
		fprintf(stderr, "Reservation ID %s not found.\n", reservation_id);
		return NULL;
	}

	if (res->state != RES_STATE_PENDING) {
		fprintf(stderr, "Reservation ID %s is not in a pending state.\n", reservation_id);
		return NULL;
	}

	return res;
}

void reservation_destroy(DataCenter *dc, Reservation *reservation) {
	// Free every VM belonging to the reservation.
	for (size_t i = 0; i < reservation->num_vms; i++) {
		VM *vm = reservation->vms[i];
		Server *server = vm->server;

		// Return the VM resources back to the hosting server.
		resources_add(&server->available, vm->type->required);

		// Remove the VM from the server's hosted VM list.
		for (size_t j = 0; j < server->num_hosted_vms; j++) {
			if (server->hosted_vms[j] == vm) {
				// Shift the remaining VMs one position to the left.
				memmove(&server->hosted_vms[j],
								&server->hosted_vms[j + 1],
								(server->num_hosted_vms - j - 1) * sizeof(VM *));

				server->num_hosted_vms--;
				break;
			}
		}

		free(vm);
		reservation->vms[i] = NULL;
	}

	reservation->num_vms = 0;

	// Find the reservation inside the Data Center reservation list.
	size_t idx;
	for (idx = 0; idx < dc->num_reservations; idx++) {
			if (&dc->reservations[idx] == reservation)
				break;
	}

	// Reservation not found (should never happen).
	if (idx == dc->num_reservations)
		return;

	// Remove the reservation by shifting the remaining ones.
	memmove(&dc->reservations[idx],
					&dc->reservations[idx + 1],
					(dc->num_reservations - idx - 1) * sizeof(Reservation));

	dc->num_reservations--;
}

/**
 * Writes an error message and terminates the child process.
 * Uses only async-signal-safe calls (write, _exit), so it is safe
 * after fork() in a multithreaded program.
 */
static void child_fail(const char *msg, int code) {
	ssize_t ignored = write(STDERR_FILENO, msg, strlen(msg));
	(void)ignored;
	_exit(code);
}

void spawn_vm_child(VM *vm, double total_dc_cpu, size_t selected_cpus) {
	// Prepare everything in the parent: after fork() the child of a
	// multithreaded process may only call async-signal-safe functions.
	char exec_abs[MAX_PATH_SIZE];
	if (absolute_path(vm->type->exec_path, exec_abs, sizeof(exec_abs)) != 0) {
		fprintf(stderr, "Failed to resolve executable path: %s\n", vm->type->exec_path);
		return;
	}

	// CPU limit = 100 * vCPU * selected_cpus / total_dc_cpu
	double percent = 100.0 * vm->type->required.cpu * (double)selected_cpus / total_dc_cpu;
	int cpulimit_percent = (int)ceil(percent);
	char percent_str[32];
	snprintf(percent_str, sizeof(percent_str), "%d", cpulimit_percent);

	char *argv[] = {
		"cpulimit",
		"-q",
		"-f",
		"-l",
		percent_str,
		"--",
		exec_abs,
		NULL
	};

	struct rlimit ram_lim;
	// Limit RAM (address space) to the VM's RAM, converted from GB to bytes
	ram_lim.rlim_cur = (rlim_t)vm->type->required.ram << 30;
	ram_lim.rlim_max = (rlim_t)vm->type->required.ram << 30;

	struct rlimit disk_lim;
	// Limit max file size to the VM's disk, converted from GB to bytes
	disk_lim.rlim_cur = (rlim_t)vm->type->required.disk << 30;
	disk_lim.rlim_max = (rlim_t)vm->type->required.disk << 30;

	pid_t pid = fork();

	if (pid == -1) {
		perror("fork");
		vm->state = VM_STATE_TERMINATED;
		return;
	}

	// Child process
	if (pid == 0) {
		// a VM fica num grupo de processos próprio, para que
		// kill(-pid, ...) chegue ao cpulimit E ao programa que ele lança.
		setpgid(0, 0);

		// O servidor bloqueia o SIGALRM e ignora o SIGPIPE; estas definições
		// passariam para a VM através do exec, por isso são repostas aqui.
		// (sigprocmask e sigaction são seguras depois do fork num programa com threads)
		sigset_t empty;
		sigemptyset(&empty);
		sigprocmask(SIG_SETMASK, &empty, NULL);

		struct sigaction dfl;
		memset(&dfl, 0, sizeof(dfl));
		dfl.sa_handler = SIG_DFL;
		sigaction(SIGPIPE, &dfl, NULL);

		if (setrlimit(RLIMIT_AS, &ram_lim) != 0)
			child_fail("setrlimit RLIMIT_AS failed\n", 1);

		if (setrlimit(RLIMIT_FSIZE, &disk_lim) != 0)
			child_fail("setrlimit RLIMIT_FSIZE failed\n", 1);

		if (chdir(vm->dir) != 0)
			child_fail("chdir to VM directory failed\n", 1);

		execvp("cpulimit", argv);
		child_fail("execvp cpulimit failed\n", 127);
	}

	// Parent process
	// O pai também cria o grupo: assim existe de certeza quando o pai continuar,
	// mesmo que o filho ainda não tenha chegado ao seu setpgid (evita uma corrida).
	setpgid(pid, pid);

	vm->pid = pid;
	vm->state = VM_STATE_RUNNING;
}

int spawn_all_vms(DataCenter *dc, Reservation *res) {
	for (size_t i = 0; i < res->num_vms; i++) {
		VM *vm = res->vms[i];
		spawn_vm_child(vm, dc->total_cpu, dc->selected_cpus);
		if (vm->state != VM_STATE_RUNNING) {
            fprintf(stderr, "Failed to start VM %s\n", vm->id);
            return 1;
		}
	}

	return 0;
}

void wait_for_all_vms(Reservation *res) {
	for (size_t i = 0; i < res->num_vms; i++) {
		VM *vm = res->vms[i];

		int status = 0;
        if (waitpid(vm->pid, &status, 0) == -1) {
            perror("waitpid");
            vm->state = VM_STATE_TERMINATED;
            continue;
        }
		if (WIFEXITED(status)) {
            // child exited normally
            vm->state = VM_STATE_TERMINATED;
        } else if (WIFSIGNALED(status)) {
            // child was terminated by a signal
            vm->state = VM_STATE_TERMINATED;
        } else {
            // unexpected state
            vm->state = VM_STATE_TERMINATED;
        }
	}
	res->state = RES_STATE_FINISHED;
}

const char *vm_state_to_string(VMState state) {
    switch (state) {
        case VM_STATE_RESERVED:   return "RESERVED";
        case VM_STATE_RUNNING:    return "RUNNING";
        case VM_STATE_TERMINATED: return "TERMINATED";
        default:                  return "UNKNOWN";
    }
}

const char *res_state_to_string(ReservationState state) {
    switch (state) {
			case RES_STATE_PENDING:  return "PENDING";
			case RES_STATE_RUNNING:  return "RUNNING";
			case RES_STATE_FINISHED: return "FINISHED";
			default:                 return "UNKNOWN";
    }
}