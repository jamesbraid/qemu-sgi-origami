/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef TESTS_FROZEN_CRIME_ENGINE_H
#define TESTS_FROZEN_CRIME_ENGINE_H

#include "hw/mips/sgi/crime-engine.h"

MemTxResult frozen_crime_engine_read(CrimeEngine *s,
                                     const CrimeEngineHost *host,
                                     hwaddr offset, uint64_t *value,
                                     unsigned size, CrimeRefusal *refusal);
MemTxResult frozen_crime_engine_write(CrimeEngine *s,
                                      const CrimeEngineHost *host,
                                      hwaddr offset, uint64_t value,
                                      unsigned size, CrimeRefusal *refusal);
void frozen_crime_engine_reset(CrimeEngine *s);
bool frozen_crime_engine_register(unsigned offset, unsigned *size);
bool frozen_crime_engine_line_coverage(const CrimeEngine *s, int x, int y,
                                       uint64_t *bits);

#endif
