// the registers i need, from RM0490
#pragma once
#include <stdint.h>
#define REG(a) (*(volatile uint32_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define FLASH_ACR    REG(0x40022000)
#define RCC_CR       REG(0x40021000)
#define RCC_IOPENR   REG(0x40021034)
#define RCC_APBENR1  REG(0x4002103C)
#define RCC_APBENR2  REG(0x40021040)
#define SYSCFG_CFGR3 REG(0x4001003C)
#define GPIOA 0x50000000u
#define GPIOB 0x50000400u
#define GPIOC 0x50000800u
#define MODER(p)   REG((p) + 0x00)
#define OSPEEDR(p) REG((p) + 0x08)
#define PUPDR(p)   REG((p) + 0x0C)
#define BSRR(p)    REG((p) + 0x18)
#define AFRL(p)    REG((p) + 0x20)
#define AFRH(p)    REG((p) + 0x24)
#define SPI1_CR1 REG(0x40013000)
#define SPI1_CR2 REG(0x40013004)
#define SPI1_SR  REG(0x40013008)
#define SPI1_DR  REG16(0x4001300C)
#define USART2_CR1 REG(0x40004400)
#define USART2_CR3 REG(0x40004408)
#define USART2_BRR REG(0x4000440C)
#define USART2_ISR REG(0x4000441C)
#define USART2_ICR REG(0x40004420)
#define USART2_RDR REG(0x40004424)
#define USART2_TDR REG(0x40004428)
#define USART2_IRQ 28
#define SYST_CSR REG(0xE000E010)
#define SYST_RVR REG(0xE000E014)
#define SYST_CVR REG(0xE000E018)
#define NVIC_ISER REG(0xE000E100)
#define SCB_AIRCR REG(0xE000ED0C)
