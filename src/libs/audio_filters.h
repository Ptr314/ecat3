// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Butterworth audio filter

#pragma once

#include <vector>
#include <cmath>
#include <cstdint>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

class ButterworthLowPassFilter {
private:
    // Коэффициенты фильтра
    float b0, b1, b2, a1, a2;
    // Состояния (задержки)
    float x1 = 0.0f, x2 = 0.0f; // предыдущие входные значения
    float y1 = 0.0f, y2 = 0.0f; // предыдущие выходные значения

public:
    // Инициализация фильтра с заданной частотой среза и частотой дискретизации
    void setup(float sampleRate, float cutoffFreq) {
        if (cutoffFreq <= 0 || cutoffFreq >= sampleRate / 2) {
            // Некорректная частота среза
            return;
        }

        // Расчет промежуточных значений
        float omega = 2.0f * M_PI * cutoffFreq / sampleRate;
        float sn = sinf(omega);
        float cs = cosf(omega);
        float alpha = sn / (2.0f * 0.7071f); // Q = 0.7071 для Баттерворта

        // Расчет коэффициентов
        b0 = (1.0f - cs) / 2.0f;
        b1 = 1.0f - cs;
        b2 = b0;
        float a0 = 1.0f + alpha;
        a1 = -2.0f * cs;
        a2 = 1.0f - alpha;

        // Нормализация коэффициентов
        b0 /= a0;
        b1 /= a0;
        b2 /= a0;
        a1 /= a0;
        a2 /= a0;
    }

    // Обработка одного отсчета
    float process(float input) {
        // Расчет выходного значения
        float output = b0 * input + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;

        // Обновление состояний
        x2 = x1;
        x1 = input;
        y2 = y1;
        y1 = output;

        return output;
    }

    // Очистка состояний фильтра
    void reset() {
        x1 = x2 = 0.0f;
        y1 = y2 = 0.0f;
    }

    // Состояние фильтра, давно стоящего на постоянном уровне value: усиление
    // на нуле частот единичное, так что вход и выход оба равны ему
    void settle(float value) {
        x1 = x2 = value;
        y1 = y2 = value;
    }

    void history(float *v) const { v[0] = x1; v[1] = x2; v[2] = y1; v[3] = y2; }
    void restore(const float *v) { x1 = v[0]; x2 = v[1]; y1 = v[2]; y2 = v[3]; }
};

class DCBlocker {
private:
    float R = 0.999f;
    float x1 = 0.0f; // предыдущее входное значение
    float y1 = 0.0f; // предыдущее выходное значение
    bool primed = false;

public:
    // Инициализация фильтра с заданной частотой среза и частотой дискретизации
    void setup(float sampleRate, float cutoffFreq) {
        R = 1.0f - (2.0f * M_PI * cutoffFreq / sampleRate);
        if (R < 0.0f) R = 0.0f;
        reset();
    }

    // Обработка одного отсчета
    float process(float input) {
        if (!primed) {
            // Первый отсчет задает исходный уровень DC, чтобы выход начинался с нуля без скачка
            x1 = input;
            primed = true;
        }
        float output = input - x1 + R * y1;
        x1 = input;
        y1 = output;
        return output;
    }

    // Очистка состояний фильтра
    void reset() {
        x1 = 0.0f;
        y1 = 0.0f;
        primed = false;
    }

    bool history(float *v) const { v[0] = x1; v[1] = y1; return primed; }
    void restore(const float *v, bool ready) { x1 = v[0]; y1 = v[1]; primed = ready; }
};

