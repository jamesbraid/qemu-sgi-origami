/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef BLOCK_CHD_H
#define BLOCK_CHD_H

/* After closing the block nodes, fold pending diffs and update exit status. */
#ifdef CONFIG_CHD
int chd_finish_folds(int status);
#else
static inline int chd_finish_folds(int status)
{
    return status;
}
#endif

#endif /* BLOCK_CHD_H */
