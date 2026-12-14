<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com> -->
<!-- Part of the eCat3 project: https://github.com/Ptr314/ecat3 -->
<!-- Description: Synthetic S05 VM2 console and interrupt wiring. -->

Стенд S05 без стороннего ПЗУ. Настоящие адресные обращения ВМ2 поступают в
MMU с исходным A0 и признаком продолжения DATIO. EF/INT/PC2 образуют один
HALT, PC3 образует отдельный VIRQ без ответчика. PB подключён к ВВ55,
INIT — к IR0; IR4 возбуждается тестовым портом. Пульт читает ВН59 через Poll.
Скрипт загружает собственные программы в тестовые ROM и RAM.

Это функциональная проверка порядка фаз. Точные моменты эффектов в CLC
и арбитраж платы относятся к S07/S08; видеовывод остаётся стендом S01.
