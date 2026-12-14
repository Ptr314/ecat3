<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com> -->
<!-- Part of the eCat3 project: https://github.com/Ptr314/ecat3 -->
<!-- Description: Synthetic S04 MMU test profile and its limits. -->

Стенд S04 использует ВМ2 с SEL=0, обычные RAM/ROM и `pk11-mmu`.
Скрипты сами записывают собственные слова в пустое ROM. Чужого ВПО и
носителей нет. Экран БК и клавиатура — каркас S01; арбитраж, захват USER
и луч ещё не моделируются. Запись в HALT ROM не проходит в USER RAM.

`pk11-mmu` проверяет HR/UR, A5, смену базы, USER-запрет HR, реальную 004
и HALT-запись в ROM. `pk11-mask` проверяет MOV/MOVB, обе байтовые полосы,
знак MOVB, групповые WE и отсутствие лишнего чтения для MOV слова.
Полный перебор по независимым термам входит в headless `--selftest`.
