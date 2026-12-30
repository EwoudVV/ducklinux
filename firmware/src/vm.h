#pragma once
#include <stdint.h>
#define VM_RAM (8u * 1024 * 1024)
#define VM_SCRATCH 4096u
// in vm.c
void vm_run(uint32_t dtb);                      // returns when linux reboots
int  vm_unlzma(uint32_t src, uint32_t olen);    // 0 is ok
uint32_t vm_byte(uint32_t a);
void vm_put(uint32_t a, uint32_t v);
uint8_t *vm_scratch(void);
void vm_reset(void);
// in main.c
void psram_read(uint32_t a, void *d, uint32_t n);
void psram_write(uint32_t a, const void *s, uint32_t n);
void flash_read(uint32_t a, void *d, uint32_t n);
void con_put(uint8_t c);
int  con_ready(void);
int  con_get(void);
void con_tick(void);
