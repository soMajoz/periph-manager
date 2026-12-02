-- ==============================================================================
-- VALORANT UNIVERSAL ARSENAL & HUMAN-LIKE CLICKER ENGINE (LOGITECH G HUB LUA)
-- ==============================================================================
-- 1. ПОЛНЫЙ АРСЕНАЛ ОРУЖИЯ: Rifles, SMGs, Sidearms, Heavy, DMRs
-- 2. HUMAN-LIKE AUTO-CLICKER ДЛЯ ПОЛУАВТОМАТОВ (Guardian, Ghost, Sheriff, Classic):
--    - Рандомизированное удержание клика (22..42 мс)
--    - Джиттер темпа стрельбы (±3..6 мс) для исключения роботизированного ритма
--    - Сдвиг фазы отдачи (SEMI_AUTO_CLICK_TO_RECOIL = 20 мс) как в ESP32 прошивке
-- 3. КУМУЛЯТИВНЫЙ ТРЕКИНГ ТРАЕКТОРИИ (GetRunningTime() без потери пикселей)
-- 4. ДИНАМИЧЕСКИЙ УЧЕТ СТОЙКИ (Crouch Ctrl) И ПРИЦЕЛИВАНИЯ (ADS ПКМ)
-- ==============================================================================

-- [1. НАСТРОЙКИ ПОЛЬЗОВАТЕЛЯ]
local IN_GAME_SENSITIVITY = 0.40    -- Ваша чувствительность в игре
local BASE_PROFILE_SENS   = 0.40    -- Базовая чувствительность профилей

local USE_TOGGLE_KEY      = false   -- true = переключение по CapsLock/NumLock, false = включен всегда
local TOGGLE_KEY          = "capslock" -- "capslock", "numlock", "scrolllock"

local CROUCH_KEY          = "ctrl"  -- Клавиша приседания ("ctrl", "lctrl")
local ADS_BUTTON          = 3       -- ПКМ (Button 3)
local FIRE_BUTTON         = 1       -- ЛКМ (Button 1)

-- Быстрое переключение оружия через боковые кнопки мыши:
-- Нажатие Button 4 переключает на Vandal, Button 5 — на Phantom (можно перенастроить)
local USE_MOUSE_SWITCHING = true
local VANDAL_SWITCH_BTN   = 4       -- Mouse Button 4 (Вперед/Назад)
local PHANTOM_SWITCH_BTN  = 5       -- Mouse Button 5

-- [2. ВСЯ БАЗА ОРУЖИЯ VALORANT (13 ПРОФИЛЕЙ)]
local WEAPONS = {
    -- --- ШТУРМОВЫЕ ВИНТОВКИ (RIFLES) ---
    VANDAL = {
        name = "Vandal",
        semi_auto = false,
        shot_period_ms = 102.56,      -- 9.75 выстр/сек
        ads_shot_period_ms = 113.96,  -- 8.775 выстр/сек (-10% ROF)
        attack_ratio = 0.55,
        pattern = { 16, 24, 28, 22, 10, 0, 0, 0, 0, 0 }
    },
    PHANTOM = {
        name = "Phantom",
        semi_auto = false,
        shot_period_ms = 90.91,       -- 11.0 выстр/сек
        ads_shot_period_ms = 101.01,  -- 9.9 выстр/сек (-10% ROF)
        attack_ratio = 0.55,
        pattern = { 12, 19, 23, 18, 8, 0, 0, 0, 0, 0 }
    },
    BULLDOG = {
        name = "Bulldog",
        semi_auto = false,
        shot_period_ms = 109.29,      -- 9.15 выстр/сек
        ads_shot_period_ms = 109.29,
        attack_ratio = 0.55,
        pattern = { 14, 20, 24, 18, 8, 0, 0, 0, 0, 0 }
    },
    GUARDIAN = {
        name = "Guardian",
        semi_auto = true,             -- Полуавтомат с human-like кликером
        shot_period_ms = 190.48,      -- 5.25 выстр/сек
        ads_shot_period_ms = 190.48,
        attack_ratio = 0.50,
        single_kick = 26              -- Вертикальный подброс одиночного выстрела
    },

    -- --- ПИСТОЛЕТЫ-ПУЛЕМЕТЫ (SMGS) ---
    SPECTRE = {
        name = "Spectre",
        semi_auto = false,
        shot_period_ms = 75.00,       -- 13.33 выстр/сек
        ads_shot_period_ms = 83.33,   -- 12.0 выстр/сек
        attack_ratio = 0.55,
        pattern = { 10, 15, 18, 19, 14, 6, 0, 0, 0, 0 }
    },
    STINGER = {
        name = "Stinger",
        semi_auto = false,
        shot_period_ms = 62.50,       -- 16.0 выстр/сек
        ads_shot_period_ms = 62.50,
        attack_ratio = 0.55,
        pattern = { 12, 17, 21, 23, 16, 8, 0, 0, 0, 0 }
    },

    -- --- ПИСТОЛЕТЫ (SIDEARMS) ---
    GHOST = {
        name = "Ghost",
        semi_auto = true,
        shot_period_ms = 148.15,      -- 6.75 выстр/сек
        ads_shot_period_ms = 148.15,
        attack_ratio = 0.45,
        single_kick = 15
    },
    SHERIFF = {
        name = "Sheriff",
        semi_auto = true,
        shot_period_ms = 250.00,      -- 4.0 выстр/сек
        ads_shot_period_ms = 250.00,
        attack_ratio = 0.50,
        single_kick = 34
    },
    CLASSIC = {
        name = "Classic",
        semi_auto = true,
        shot_period_ms = 148.15,      -- 6.75 выстр/сек
        ads_shot_period_ms = 148.15,
        attack_ratio = 0.45,
        single_kick = 11
    },
    FRENZY = {
        name = "Frenzy",
        semi_auto = false,            -- Автоматический пистолет
        shot_period_ms = 100.00,      -- 10.0 выстр/сек
        ads_shot_period_ms = 100.00,
        attack_ratio = 0.55,
        pattern = { 14, 20, 24, 22, 12, 0, 0, 0, 0, 0 }
    },

    -- --- ПУЛЕМЕТЫ (HEAVY) ---
    ARES = {
        name = "Ares",
        semi_auto = false,
        shot_period_ms = 83.33,       -- 12.0 выстр/сек
        ads_shot_period_ms = 83.33,
        attack_ratio = 0.55,
        pattern = { 9, 13, 16, 17, 15, 8, 0, 0, 0, 0 }
    },
    ODIN = {
        name = "Odin",
        semi_auto = false,
        shot_period_ms = 64.10,       -- 15.6 выстр/сек
        ads_shot_period_ms = 64.10,
        attack_ratio = 0.55,
        pattern = { 8, 12, 14, 16, 14, 8, 0, 0, 0, 0 }
    },

    -- --- СНАЙПЕРСКИЕ ВИНТОВКИ ---
    OUTLAW = {
        name = "Outlaw",
        semi_auto = true,
        shot_period_ms = 363.64,      -- 2.75 выстр/сек
        ads_shot_period_ms = 363.64,
        attack_ratio = 0.45,
        single_kick = 38
    }
}

-- Активное оружие: "VANDAL", "PHANTOM", "GUARDIAN", "GHOST", "SHERIFF", "SPECTRE" и др.
local ACTIVE_WEAPON = "VANDAL"

-- [3. МОДИФИКАТОРЫ СТОЙКИ И ПРИЦЕЛА]
local MOD_CROUCH = 0.82  -- Снижение отдачи в приседе (~18%)
local MOD_ADS    = 0.85  -- Снижение отдачи в прицеле (~15%)

local function round(val)
    return math.floor(val + 0.5)
end

-- Расчет кумулятивного смещения Y для автоматического оружия
local function GetCumulativeTargetY(weapon, elapsed_ms, period_ms)
    local shot_idx = math.floor(elapsed_ms / period_ms) + 1
    local shot_t   = elapsed_ms % period_ms

    local attack_duration = period_ms * weapon.attack_ratio
    local progress = 1.0
    if shot_t < attack_duration then
        progress = math.sin((shot_t / attack_duration) * (math.pi / 2))
    end

    local total_y = 0
    local max_shots = #weapon.pattern

    for i = 1, math.min(shot_idx - 1, max_shots) do
        total_y = total_y + weapon.pattern[i]
    end

    if shot_idx <= max_shots then
        total_y = total_y + (weapon.pattern[shot_idx] * progress)
    end

    return total_y
end

-- [4. ВЫЧИСЛИТЕЛЬНЫЙ ДВИЖОК ДЛЯ АВТОМАТИЧЕСКОГО ОРУЖИЯ]
local function HandleFullAuto(weapon, sens_ratio)
    local start_time   = GetRunningTime()
    local total_sent_y = 0.0
    local residual_y   = 0.0

    while IsMouseButtonPressed(FIRE_BUTTON) do
        local now = GetRunningTime()
        local elapsed_ms = math.max(0, now - start_time)

        local is_crouch = IsModifierPressed(CROUCH_KEY) or IsModifierPressed("lctrl")
        local is_ads    = IsMouseButtonPressed(ADS_BUTTON)

        local current_mult = sens_ratio
        local current_period = weapon.shot_period_ms

        if is_crouch then current_mult = current_mult * MOD_CROUCH end
        if is_ads then
            current_mult = current_mult * MOD_ADS
            current_period = weapon.ads_shot_period_ms
        end

        local ideal_target_y = GetCumulativeTargetY(weapon, elapsed_ms, current_period) * current_mult
        local needed_delta_y = (ideal_target_y - total_sent_y) + residual_y
        local move_y = round(needed_delta_y)
        
        residual_y = needed_delta_y - move_y

        if move_y ~= 0 then
            MoveMouseRelative(0, move_y)
            total_sent_y = total_sent_y + move_y
        end

        Sleep(10)
    end
end

-- [5. HUMAN-LIKE КЛИКЕР И КОМПЕНСАЦИЯ ДЛЯ ПОЛУАВТОМАТОВ (Guardian, Ghost, Sheriff)]
local function HandleSemiAuto(weapon, sens_ratio)
    local residual_y = 0.0

    while IsMouseButtonPressed(FIRE_BUTTON) do
        local is_crouch = IsModifierPressed(CROUCH_KEY) or IsModifierPressed("lctrl")
        local is_ads    = IsMouseButtonPressed(ADS_BUTTON)

        local current_mult = sens_ratio
        if is_crouch then current_mult = current_mult * MOD_CROUCH end
        if is_ads then current_mult = current_mult * MOD_ADS end

        -- 1. Эмуляция нажатия ЛКМ
        PressMouseButton(1)
        local click_time = GetRunningTime()

        -- Рандомизация времени удержания (22..38 мс) как у реального пальца игрока
        local hold_ms = math.random(22, 38)
        Sleep(hold_ms)
        ReleaseMouseButton(1)

        -- 2. Фазовый сдвиг отдачи: в движке отдача начинается через ~20 мс после клика
        local recoil_start = click_time + 20
        local attack_ms = weapon.shot_period_ms * weapon.attack_ratio
        local recoil_end = recoil_start + attack_ms
        local sent_this_shot = 0.0

        -- Джиттер темпа выстрелов (±4 мс) для исключения детекта регулярного интервала
        local cadence_jitter = math.random(-4, 4)
        local next_shot_time = click_time + weapon.shot_period_ms + cadence_jitter

        -- 3. Компенсация единичного подброса полуавтомата
        while GetRunningTime() < next_shot_time do
            if not IsMouseButtonPressed(FIRE_BUTTON) then return end

            local now = GetRunningTime()
            if now >= recoil_start and now <= recoil_end then
                local progress = math.sin(((now - recoil_start) / attack_ms) * (math.pi / 2))
                local target_y = (weapon.single_kick * current_mult) * progress
                local needed = (target_y - sent_this_shot) + residual_y
                local move = round(needed)
                residual_y = needed - move
                if move ~= 0 then
                    MoveMouseRelative(0, move)
                    sent_this_shot = sent_this_shot + move
                end
            end
            Sleep(10)
        end
    end
end

-- [6. ТОЧКА ВХОДА И ПЕРЕКЛЮЧЕНИЕ ОРУЖИЯ]
function OnEvent(event, arg)
    -- Быстрое переключение оружия боковыми кнопками
    if USE_MOUSE_SWITCHING and event == "MOUSE_BUTTON_PRESSED" then
        if arg == VANDAL_SWITCH_BTN then
            ACTIVE_WEAPON = "VANDAL"
            OutputLogMessage(">> [VALORANT] Active Weapon: VANDAL\n")
            return
        elseif arg == PHANTOM_SWITCH_BTN then
            ACTIVE_WEAPON = "PHANTOM"
            OutputLogMessage(">> [VALORANT] Active Weapon: PHANTOM\n")
            return
        end
    end

    local is_enabled = true
    if USE_TOGGLE_KEY then
        is_enabled = IsKeyLockOn(TOGGLE_KEY)
    end

    if is_enabled and event == "MOUSE_BUTTON_PRESSED" and arg == FIRE_BUTTON then
        local weapon = WEAPONS[ACTIVE_WEAPON]
        local sens_ratio = BASE_PROFILE_SENS / math.max(0.01, IN_GAME_SENSITIVITY)

        if weapon.semi_auto then
            HandleSemiAuto(weapon, sens_ratio)
        else
            HandleFullAuto(weapon, sens_ratio)
        end
    end
end
