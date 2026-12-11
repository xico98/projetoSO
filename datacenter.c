#include "datacenter.h"
#include "datacenter_utils.h"

#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>

int datacenter_init(DataCenter *dc) {
  dc->servers = NULL;
  dc->num_servers = 0;

  dc->num_vm_types = 0;

  dc->num_reservations = 0;

  dc->configured = 0;

  dc->total_cpu = 0.0;

  dc->selected_cpus = 0;

  if (pthread_mutex_init(&dc->lock, NULL) != 0){
    fprintf(stderr, "Failed to initialize Data Center lock.\n");
    return 1;
  }

  return 0;
}

void datacenter_destroy(DataCenter *dc) {
  for (size_t i = 0; i < dc->num_reservations; i++) {
    Reservation *res = &dc->reservations[i];
    if (res->state == RES_STATE_RUNNING) {
      wait_for_all_vms(res);
    }
  }

  for (size_t i = 0; i < dc->num_servers; i++) {
    for(size_t j = 0; j < dc->servers[i].num_hosted_vms; j++){
      free(dc->servers[i].hosted_vms[j]);
    }
  }
  free(dc->servers);
  pthread_mutex_destroy(&dc->lock);
}

int datacenter_configure(DataCenter *dc, size_t num_servers, Resources *resources){
  if(dc->configured){
    fprintf(stderr, "Data Center is already configured!\n");
    return 1;
  }

  if (num_servers == 0 || resources->ram == 0 || resources->disk == 0 || resources->cpu <= 0.0) {
    fprintf(stderr, "Invalid configuration values.\n");
    return 1;
  }

  dc->servers = (Server*)malloc(num_servers*sizeof(Server));

  if(dc->servers == NULL){
    fprintf(stderr, "Failed to allocate memory for servers.\n");
    return 1;
  }

  dc->total_cpu = 0.0;

  for (size_t i = 0; i < num_servers; i++) {
    dc->servers[i].id = i+1;
    dc->servers[i].total = *resources;
    dc->servers[i].available = *resources;
    dc->servers[i].num_hosted_vms = 0;
    dc->total_cpu += resources->cpu;
  }

  dc->num_servers = num_servers;
  dc->configured = 1;

  return 0;
}

static int datacenter_define_VM_unlocked(DataCenter *dc, VMType *type){
  if (!dc->configured) {
    fprintf(stderr, "Data Center needs to be configured!\n");
    return 1;
  }

  if(VMType_exists(dc, type->id) != NULL){
    fprintf(stderr, "VM type with id %s already exists.\n", type->id);
    return 1;
  }

  if (!file_exists(type->exec_path)) {
    fprintf(stderr, "Invalid executable path.\n");
    return 1;
  }

  if (!path_exists(type->input_folder)) {
    fprintf(stderr, "Invalid input folder.\n");
    return 1;
  }

  if(dc->num_vm_types >= MAX_VM_TYPES){
    fprintf(stderr, "Maximum of VM types reached.\n");
    return 1;
  }
  
  dc->vm_types[dc->num_vm_types++] = *type;

  return 0;
}

int datacenter_define_VM(DataCenter *dc, VMType *type){
  pthread_mutex_lock(&dc->lock);
  int ret = datacenter_define_VM_unlocked(dc, type);
  pthread_mutex_unlock(&dc->lock);
  return ret;
}

// Caller must hold dc->lock.
static int datacenter_reserve_unlocked(DataCenter *dc, Reservation *reservation){
  if (!dc->configured) {
    fprintf(stderr, "Data Center needs to be configured!\n");
    return 1;
  }

  if(reservation_validate(dc, reservation) != 0){
    return 1;
  }

  if (dc->num_reservations >= MAX_RESERVATIONS){
    fprintf(stderr, "Max number of reservations reached\n");
    return 1;
  }

  if (reservation_commit(dc, reservation) != 0)
    return 1;

  dc->reservations[dc->num_reservations] = *reservation;
  dc->num_reservations++;

  return 0;
}

int datacenter_reserve(DataCenter *dc, Reservation *reservation) {
  pthread_mutex_lock(&dc->lock);
  int ret = datacenter_reserve_unlocked(dc, reservation);
  pthread_mutex_unlock(&dc->lock);
  return ret;
}


static int datacenter_execute_unlocked(DataCenter *dc, const char *reservation_id) {
  if(!dc->configured){
    fprintf(stderr, "Data Center needs to be configured!\n");
    return 1;
  }

  Reservation *res = find_pending_reservation(dc, reservation_id);
  if (!res) return 1;

  // Create base directory
  if (mkdir(CLOUDIST_BASE_DIR, 0755) == -1 && errno != EEXIST) {
    fprintf(stderr, "Failed to create %s.\n", CLOUDIST_BASE_DIR);
    return 1;
  }

  // Create reservation directory
  char res_dir[MAX_PATH_SIZE];
  int n = snprintf(res_dir, sizeof(res_dir), "%s/%s", CLOUDIST_BASE_DIR, res->id);
  if (n < 0 || (size_t)n >= sizeof(res_dir)) {
    fprintf(stderr, "Path too long for reservation %s.\n", res->id);
    return 1;
  }
  if (mkdir(res_dir, 0755) == -1 && errno != EEXIST) {
    fprintf(stderr, "Failed to create %s.\n", res_dir);
    return 1;
  }

  // Create and populate each VM directory
  for (size_t i = 0; i < res->num_vms; i++) {
    VM *vm = res->vms[i];

    n = snprintf(vm->dir, sizeof(vm->dir), "%s/%s", res_dir, vm->id);
    if (n < 0 || (size_t)n >= sizeof(vm->dir)) {
      fprintf(stderr, "Path too long for VM %s.\n", vm->id);
      return 1;
    }
    if (mkdir(vm->dir, 0755) == -1 && errno != EEXIST) {
      fprintf(stderr, "Failed to create %s.\n", vm->dir);
      return 1;
    }
    if (copy_directory(vm->type->input_folder, vm->dir) != 0) {
      fprintf(stderr, "Failed to copy input directory for VM %s.\n", vm->id);
      return 1;
    }
  }

  if (spawn_all_vms(dc, res) != 0) return 1;

  res->state = RES_STATE_RUNNING;
  clock_gettime(CLOCK_MONOTONIC, &res->start_time);   // o TIMEOUT conta a partir daqui

  return 0;
}

int datacenter_execute(DataCenter *dc, const char *reservation_id){
  pthread_mutex_lock(&dc->lock);
  int ret = datacenter_execute_unlocked(dc, reservation_id);
  pthread_mutex_unlock(&dc->lock);
  return ret;
}

static int datacenter_list_unlocked(DataCenter *dc) {
  if (!dc->configured) {
    fprintf(stderr, "Data Center needs to be configured!\n");
    return 1;
  }

  printf("=================================== DATA CENTER STATUS ===================================\n");
  printf("\n[ PHYSICAL SERVERS ] (%zu total)\n", dc->num_servers);
  printf("------------------------------------------------------------------------------------------\n");

  for (size_t i = 0; i < dc->num_servers; i++) {
    Server server = dc->servers[i];

    Resources used = server.total;
    resources_sub(&used, server.available);

    printf(" Server #%zu\n", server.id);
    printf("   ├─ Resources Total     : %6.2f vCPUs | %3zu GB RAM | %3zu GB Disk\n",
            server.total.cpu, server.total.ram, server.total.disk);
    printf("   ├─ Resources Used      : %6.2f vCPUs | %3zu GB RAM | %3zu GB Disk\n",
            used.cpu, used.ram, used.disk);
    printf("   ├─ Resources Available : %6.2f vCPUs | %3zu GB RAM | %3zu GB Disk\n",
            server.available.cpu, server.available.ram, server.available.disk);
    printf("   └─ Hosted VMs (%zu):\n", server.num_hosted_vms);

    if (server.num_hosted_vms == 0) {
      printf("        (None)\n");
    } else {
      for (size_t j = 0; j < server.num_hosted_vms; j++) {
        VM *vm = server.hosted_vms[j];
        const char *prefix = (j == server.num_hosted_vms - 1) ? "└──" : "├──";

        printf("        %s VM ID : %-16s | Type: %-10s | State: %-10s",
                prefix,
                vm->id,
                vm->type ? vm->type->id : "Unknown",
                vm_state_to_string(vm->state));

        if (vm->state == VM_STATE_RUNNING) {
          printf(" | PID: %d", (int)vm->pid);
        }
        printf("\n");
      }
    }
    printf("\n");
  }

  printf("[ DEFINED VM TYPES ] (%zu registered)\n", dc->num_vm_types);
  printf("------------------------------------------------------------------------------------------\n");
  if (dc->num_vm_types == 0) {
    printf(" (None)\n\n");
  } else {
      for (size_t i = 0; i < dc->num_vm_types; i++) {
        VMType vt = dc->vm_types[i];
        printf("  * Type ID: %-12s | Requirements: %.2f vCPU, %zu GB RAM, %zu GB Disk\n",
                vt.id, vt.required.cpu, vt.required.ram, vt.required.disk);
        printf("    ├─ Executable : %s\n", vt.exec_path);
        printf("    └─ Input Dir  : %s\n\n", vt.input_folder);
      }
      printf("\n");
  }

  printf("[ RESERVATIONS ] (%zu total)\n", dc->num_reservations);
  printf("------------------------------------------------------------------------------------------\n");
  if (dc->num_reservations == 0) {
    printf(" (None)\n\n");
  } else {
    for (size_t i = 0; i < dc->num_reservations; i++) {
      Reservation res = dc->reservations[i];
      printf("  * Reservation ID: %-12s | State: %-8s | Total VMs: %zu\n",
              res.id, res_state_to_string(res.state), res.num_vms);

      printf("    ├─ Requested Pairs:\n");
      for (size_t k = 0; k < res.items_count; k++) {
        printf("    │    • %-12s : %zu unit(s)\n", res.items[k].vm_type_id, res.items[k].amount);
      }

      printf("    └─ Allocated VMs:\n");
      if (res.num_vms == 0) {
        printf("         (None)\n");
      } else {
          for (size_t k = 0; k < res.num_vms; k++) {
            VM *vm = res.vms[k];
            const char *prefix = (k == res.num_vms - 1) ? "└──" : "├──";
            printf("         %s ID: %-15s | Host Server: #%zu\n",
                    prefix,
                    vm->id,
                    vm->server->id);
          }
      }
      printf("\n");
    }
  }

  printf("================================================================--------------------------\n\n");
  return 0;
}

int datacenter_list(DataCenter *dc){
  pthread_mutex_lock(&dc->lock);
  int ret = datacenter_list_unlocked(dc);
  pthread_mutex_unlock(&dc->lock);
  return ret;
}

void datacenter_wait(unsigned int delay_ms){
  struct timespec delay = (struct timespec){delay_ms / 1000, (delay_ms % 1000) * 1000000};
  nanosleep(&delay, NULL);
}

static int datacenter_finished_unlocked(DataCenter *dc) {
  int failed = 0;
  size_t i = 0;

  while (i < dc->num_reservations) {
    Reservation *res = &dc->reservations[i];

    if (res->state != RES_STATE_RUNNING) {
      i++;
      continue;
    }

    for (size_t j = 0; j < res->num_vms; j++) {
      VM *vm = res->vms[j];

      if (vm->state != VM_STATE_RUNNING) {
        continue;
      }

      int status = 0;
      pid_t result;

      do {
        result = waitpid(vm->pid, &status, WNOHANG);
      } while (result == -1 && errno == EINTR);

      if (result == 0) {
        continue;
      }

      if (result == -1) {
        perror("waitpid");
        failed = 1;
        continue;
      }

      if (WIFEXITED(status) || WIFSIGNALED(status)) {
        vm->state = VM_STATE_TERMINATED;
      }
    }

    int all_terminated = 1;
    for (size_t j = 0; j < res->num_vms; j++) {
      if (res->vms[j]->state != VM_STATE_TERMINATED) {
        all_terminated = 0;
        break;
      }

      // o cpulimit pode terminar com o SIGTERM sem que o programa
      // da VM termine (se o ignorar). Nesse caso a VM só acabou quando o seu
      // grupo de processos deixar de existir (kill com sinal 0 só verifica).
      if (res->term_sent && kill(-res->vms[j]->pid, 0) == 0) {
        all_terminated = 0;
        break;
      }
    }

    if (all_terminated) {
      // reserva terminada por timeout -> avisa o cliente
      // (só se ainda estiver ligado; senão o PID pode já ser de outro processo)
      // (client_pid > 0: kill(0, ...) enviaria o sinal a todo o grupo do servidor!)
      if (res->term_sent && res->client_connected && res->client_pid > 0) {
        kill(res->client_pid, SIGUSR1);
      }
      reservation_destroy(dc, res);
      // The next reservation has shifted into index i.
    } else {
      i++;
    }
  }

  return failed;
}

int datacenter_finished(DataCenter *dc){
  pthread_mutex_lock(&dc->lock);
  int ret = datacenter_finished_unlocked(dc);
  pthread_mutex_unlock(&dc->lock);
  return ret;
}

int datacenter_list_vms(DataCenter *dc, VMInfo *out, size_t max, size_t *count){
  pthread_mutex_lock(&dc->lock);

  if (!dc->configured) {
    pthread_mutex_unlock(&dc->lock);
    return 1;
  }

  size_t n = 0;
  for (size_t i = 0; i < dc->num_servers; i++) {
    Server *server = &dc->servers[i];

    for (size_t j = 0; j < server->num_hosted_vms && n < max; j++) {
      VM *vm = server->hosted_vms[j];
      VMInfo *info = &out[n++];

      memset(info, 0, sizeof(*info));
      strncpy(info->vm_id, vm->id, MAX_VM_ID_STRING - 1);
      if (vm->type != NULL) {
        strncpy(info->vm_type_id, vm->type->id, MAX_STRING_SIZE - 1);
      }
      info->client_id = (int)vm->client_id;
      info->server_id = server->id;
      info->state = (char)vm->state;
    }
  }

  *count = n;
  pthread_mutex_unlock(&dc->lock);
  return 0;
}

void datacenter_client_disconnect(DataCenter *dc, unsigned int client_id){
  pthread_mutex_lock(&dc->lock);

  size_t i = 0;
  while (i < dc->num_reservations) {
    Reservation *res = &dc->reservations[i];

    if (res->client_id == client_id && res->state == RES_STATE_PENDING) {
      // reservation_destroy shifts the next reservation into index i
      reservation_destroy(dc, res);
    } else {
      if (res->client_id == client_id) {
        // a reserva em execução continua, mas o cliente já não
        // está ligado, por isso não lhe vamos enviar o SIGUSR1
        res->client_connected = 0;
      }
      i++;
    }
  }

  pthread_mutex_unlock(&dc->lock);
}

/* ---------------- Duração máxima das reservas ---------------- */

/**
 * Devolve o tempo decorrido entre dois instantes, em segundos.
 */
static double elapsed_seconds(const struct timespec *from, const struct timespec *to){
  return (double)(to->tv_sec - from->tv_sec) +
         (double)(to->tv_nsec - from->tv_nsec) / 1e9;
}

/**
 * Envia um sinal ao grupo de processos de cada VM da reserva. Cada VM corre no
 * seu próprio grupo (ver spawn_vm_child), por isso kill(-pid) chega ao cpulimit
 * e ao programa que ele lançou, mesmo que o cpulimit já tenha terminado.
 */
static void signal_reservation_vms(Reservation *res, int sig){
  for (size_t i = 0; i < res->num_vms; i++) {
    VM *vm = res->vms[i];
    if (vm->pid > 0) {   // pid <= 0 enviaria o sinal a outros processos!
      kill(-vm->pid, sig);
    }
  }
}

void datacenter_check_timeouts(DataCenter *dc){
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);

  pthread_mutex_lock(&dc->lock);

  for (size_t i = 0; i < dc->num_reservations; i++) {
    Reservation *res = &dc->reservations[i];

    // só interessam reservas em execução e com TIMEOUT
    if (res->state != RES_STATE_RUNNING || res->timeout == 0) {
      continue;
    }

    if (!res->term_sent &&
        elapsed_seconds(&res->start_time, &now) >= (double)res->timeout) {
      // 1. TIMEOUT ultrapassado: pede às VMs para terminarem
      fprintf(stderr, "Reservation %s exceeded its timeout (%us): sending SIGTERM.\n",
              res->id, res->timeout);
      signal_reservation_vms(res, SIGTERM);
      res->term_sent = 1;
      res->term_time = now;

    } else if (res->term_sent && !res->kill_sent &&
               elapsed_seconds(&res->term_time, &now) >= 2.0) {
      // 2. não terminaram em 2 segundos: termina-as à força
      fprintf(stderr, "Reservation %s did not stop within 2s: sending SIGKILL.\n", res->id);
      signal_reservation_vms(res, SIGKILL);
      res->kill_sent = 1;
    }
  }

  // 3. recolhe as VMs que terminaram; quando todas as VMs de uma reserva
  //    terminada por timeout morrerem, envia o SIGUSR1 ao cliente
  datacenter_finished_unlocked(dc);

  pthread_mutex_unlock(&dc->lock);
}
