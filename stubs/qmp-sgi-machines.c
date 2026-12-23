/* SPDX-License-Identifier: BSD-3-Clause */
/* Stubs for targets without an SGI machine. */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/qapi-commands-sgi-machines.h"

SGIMachines *qmp_query_sgi_machines(Error **errp)
{
    error_setg(errp, "no SGI machine is supported on this target");
    return NULL;
}

SGIMachineCheck *qmp_check_sgi_machine(
    const char *machine, const char *topology, bool has_population,
    uint32List *population, const char *processor, bool has_memory,
    uint32_t memory, bool has_graphics, SGICheckGraphicsList *graphics,
    bool has_boards, SGICheckBoardList *boards, Error **errp)
{
    error_setg(errp, "no SGI machine is supported on this target");
    return NULL;
}
