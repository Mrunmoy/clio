/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */
/* Keeps the Clio dictionary in flash so clio::sinks::text_sink can format on the device.
 * Place inside SECTIONS before the RAM sections; defines __start_clio_dict / __stop_clio_dict. */
clio_dict : ALIGN(4)
{
    PROVIDE_HIDDEN(__start_clio_dict = .);
    KEEP(*(clio_dict))
    PROVIDE_HIDDEN(__stop_clio_dict = .);
} > FLASH
