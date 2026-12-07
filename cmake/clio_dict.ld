/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */
/* Clio dictionary placement. INSERT into a target linker script's SECTIONS (or include it there).
 * INFO makes the section non-allocated: descriptors stay in the ELF for `clio dict` and take no
 * flash or RAM. For device-side text formatting use clio_dict_alloc.ld instead. */
SECTIONS
{
    clio_dict (INFO) : { KEEP(*(clio_dict)) }
}
