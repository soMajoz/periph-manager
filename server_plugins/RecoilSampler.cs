using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using Newtonsoft.Json;
using Oxide.Core;
using Oxide.Core.Plugins;
using UnityEngine;

namespace Oxide.Plugins
{
    [Info("RecoilSampler", "Peripheral Manager", "1.0.0")]
    [Description("Collects standing, unmodified AK recoil samples and protects admin god-mode item condition.")]
    public class RecoilSampler : RustPlugin
    {
        private const string AdminPermission = "recoilsampler.admin";
        private const string DefaultWeapon = "rifle.ak";
        private const string DataFileName = "RecoilSampler";

        private PluginConfig config;
        private StoredData storedData;
        private readonly Dictionary<ulong, CaptureSession> sessions = new Dictionary<ulong, CaptureSession>();
        private Timer sampleTimer;

        #region Data models

        private class PluginConfig
        {
            [JsonProperty("Default pattern count")]
            public int DefaultPatternCount = 100;

            [JsonProperty("Shots per pattern")]
            public int ShotsPerPattern = 30;

            [JsonProperty("New pattern gap in seconds")]
            public float NewPatternGapSeconds = 0.6f;

            [JsonProperty("Maximum observed per-shot angle change before invalidating a pattern")]
            public float MaximumObservedPerShotDegrees = 8.0f;

            [JsonProperty("Only accept this weapon shortname")]
            public string WeaponShortname = DefaultWeapon;

            [JsonProperty("Reject weapons with contents/modules")]
            public bool RequireNoModules = true;

            [JsonProperty("Reject crouched or ducked shots")]
            public bool RequireStanding = true;
        }

        private class StoredData
        {
            [JsonProperty("Admin god-mode users")]
            public HashSet<ulong> GodModeUsers = new HashSet<ulong>();
        }

        private class CaptureSession
        {
            public ulong UserId;
            public int RequestedPatterns;
            public readonly List<PatternRecord> Patterns = new List<PatternRecord>();
            public readonly List<ShotRecord> CurrentPattern = new List<ShotRecord>();
            public float LastShotTime = -1.0f;
            public float PreviousYaw;
            public float PreviousPitch;
            public float BaselineYaw;
            public float BaselinePitch;
            public bool HasOrientation;
            public bool WarnedAboutFilter;
        }

        private class PatternRecord
        {
            public int Pattern;
            public List<ShotRecord> Shots = new List<ShotRecord>();
        }

        private class ShotRecord
        {
            public int Shot;
            public float YawDelta;
            public float PitchDelta;
            public float CumulativeYaw;
            public float CumulativePitch;
        }

        private class ExportFile
        {
            public string Format = "recoil-sampler-v1";
            public string Weapon = DefaultWeapon;
            public string Conditions = "standing, ADS state not recorded, no weapon modules";
            public string TableMethod = "per-shot median (observed eye rotation deltas)";
            public string TableUnits = "degrees";
            public int Patterns;
            public int ShotsPerPattern;
            public string CreatedUtc;
            public List<ShotStatistics> Shots = new List<ShotStatistics>();
            public List<MostProbableShot> MostProbableTable = new List<MostProbableShot>();
        }

        private class MostProbableShot
        {
            public int Shot;
            public float Yaw;
            public float Pitch;
            public float CumulativeYaw;
            public float CumulativePitch;
        }

        private class ShotStatistics
        {
            public int Shot;
            public int Samples;
            public float MeanYaw;
            public float MedianYaw;
            public float P10Yaw;
            public float P90Yaw;
            public float MeanPitch;
            public float MedianPitch;
            public float P10Pitch;
            public float P90Pitch;
            public float MeanCumulativeYaw;
            public float MeanCumulativePitch;
        }

        #endregion

        #region Oxide lifecycle and configuration

        protected override void LoadDefaultConfig()
        {
            config = new PluginConfig();
            SaveConfig();
        }

        protected override void LoadConfig()
        {
            base.LoadConfig();
            try
            {
                config = Config.ReadObject<PluginConfig>();
            }
            catch
            {
                PrintWarning("Invalid config, restoring defaults.");
                LoadDefaultConfig();
            }

            config.DefaultPatternCount = Mathf.Clamp(config.DefaultPatternCount, 1, 1000);
            config.ShotsPerPattern = Mathf.Clamp(config.ShotsPerPattern, 1, 100);
            config.NewPatternGapSeconds = Mathf.Clamp(config.NewPatternGapSeconds, 0.2f, 5.0f);
            config.MaximumObservedPerShotDegrees = Mathf.Clamp(config.MaximumObservedPerShotDegrees, 2.0f, 45.0f);
            config.WeaponShortname = DefaultWeapon;
        }

        protected override void SaveConfig()
        {
            Config.WriteObject(config, true);
        }

        private void Init()
        {
            permission.RegisterPermission(AdminPermission, this);
            LoadData();
            sampleTimer = timer.Every(0.05f, SampleActivePlayers);
        }

        private void Unload()
        {
            foreach (CaptureSession session in sessions.Values.ToList())
            {
                SaveExport(session);
            }

            SaveData();
            if (sampleTimer != null && !sampleTimer.Destroyed)
            {
                sampleTimer.Destroy();
            }
        }

        private void OnServerSave()
        {
            SaveData();
            foreach (CaptureSession session in sessions.Values)
            {
                SaveExport(session);
            }
        }

        private void LoadData()
        {
            try
            {
                storedData = Interface.Oxide.DataFileSystem.ReadObject<StoredData>(DataFileName);
            }
            catch
            {
                storedData = new StoredData();
            }

            if (storedData == null || storedData.GodModeUsers == null)
            {
                storedData = new StoredData();
            }
        }

        private void SaveData()
        {
            Interface.Oxide.DataFileSystem.WriteObject(DataFileName, storedData);
        }

        #endregion

        #region Capture

        [ChatCommand("recoil")]
        private void RecoilChatCommand(BasePlayer player, string command, string[] args)
        {
            if (!IsAdmin(player))
            {
                SendReply(player, "Требуются права администратора.");
                return;
            }

            string subcommand = args != null && args.Length > 0 ? args[0].ToLowerInvariant() : "help";
            switch (subcommand)
            {
                case "start":
                    int count = config.DefaultPatternCount;
                    if (args.Length > 1 && !int.TryParse(args[1], out count))
                    {
                        SendReply(player, "Использование: /recoil start [количество магазинов]");
                        return;
                    }

                    StartCapture(player, Mathf.Clamp(count, 1, 1000));
                    return;

                case "stop":
                    StopCapture(player, true);
                    return;

                case "status":
                    SendStatus(player);
                    return;

                case "export":
                    if (sessions.TryGetValue(player.userID, out CaptureSession exportSession))
                    {
                        SaveExport(exportSession);
                        SendReply(player, "Экспорт сохранён.");
                    }
                    else
                    {
                        SendReply(player, "Активной сессии нет.");
                    }
                    return;

                case "god":
                    ToggleGodModeProtection(player, args.Length > 1 ? args[1] : null);
                    return;

                default:
                    SendReply(player, "/recoil start [100] | stop | status | export | god [on|off]");
                    return;
            }
        }

        [ConsoleCommand("recoil.capture.start")]
        private void RecoilConsoleStart(ConsoleSystem.Arg arg)
        {
            BasePlayer player = arg.Player();
            if (player == null || !IsAdmin(player))
            {
                arg.ReplyWith("Only an in-game admin can start a capture.");
                return;
            }

            int count = config.DefaultPatternCount;
            if (arg.Args != null && arg.Args.Length > 0)
            {
                int.TryParse(arg.Args[0], out count);
            }

            StartCapture(player, Mathf.Clamp(count, 1, 1000));
        }

        [ConsoleCommand("recoil.capture.stop")]
        private void RecoilConsoleStop(ConsoleSystem.Arg arg)
        {
            BasePlayer player = arg.Player();
            if (player == null || !IsAdmin(player))
            {
                arg.ReplyWith("Only an in-game admin can stop a capture.");
                return;
            }

            StopCapture(player, true);
        }

        private void StartCapture(BasePlayer player, int patterns)
        {
            CaptureSession session = new CaptureSession
            {
                UserId = player.userID,
                RequestedPatterns = patterns
            };
            sessions[player.userID] = session;
            SaveExport(session);
            SendReply(player, $"Сбор AK запущен: {patterns} магазинов по {config.ShotsPerPattern} выстрелов. Только стоя, без модулей, без ручной компенсации.");
        }

        private void StopCapture(BasePlayer player, bool notify)
        {
            if (player == null || !sessions.Remove(player.userID))
            {
                if (notify && player != null) SendReply(player, "Активной сессии нет.");
                return;
            }

            SaveData();
            if (notify) SendReply(player, "Сбор остановлен. Уже завершённые магазины сохранены.");
        }

        private void SendStatus(BasePlayer player)
        {
            if (!sessions.TryGetValue(player.userID, out CaptureSession session))
            {
                SendReply(player, "Сбор не запущен.");
                return;
            }

            SendReply(player, $"AK: {session.Patterns.Count}/{session.RequestedPatterns} магазинов, текущий магазин {session.CurrentPattern.Count}/{config.ShotsPerPattern}.");
        }

        private void OnWeaponFired(BaseProjectile instance, BasePlayer player, ItemModProjectile component, ProtoBuf.ProjectileShoot projectileShoot)
        {
            if (instance == null || player == null || !sessions.TryGetValue(player.userID, out CaptureSession session)) return;
            if (!IsTargetWeapon(instance) || player.GetHeldEntity() != instance) return;

            if (config.RequireStanding && IsCrouched(player))
            {
                InvalidateCurrent(player, session, "зафиксировано приседание/duck");
                return;
            }

            if (config.RequireNoModules && HasWeaponModules(instance))
            {
                InvalidateCurrent(player, session, "на АК обнаружен модуль");
                return;
            }

            float now = Time.realtimeSinceStartup;
            if (session.CurrentPattern.Count > 0 && now - session.LastShotTime > config.NewPatternGapSeconds)
            {
                InvalidateCurrent(player, session, "магазин был прерван");
            }

            Vector3 euler = player.eyes.rotation.eulerAngles;
            float yaw = NormalizeAngle(euler.y);
            float pitch = NormalizeAngle(euler.x);
            if (!session.HasOrientation)
            {
                session.BaselineYaw = yaw;
                session.BaselinePitch = pitch;
                session.PreviousYaw = yaw;
                session.PreviousPitch = pitch;
                session.HasOrientation = true;
            }

            float yawDelta = Mathf.DeltaAngle(session.PreviousYaw, yaw);
            float pitchDelta = Mathf.DeltaAngle(session.PreviousPitch, pitch);
            if (Mathf.Abs(yawDelta) > config.MaximumObservedPerShotDegrees ||
                Mathf.Abs(pitchDelta) > config.MaximumObservedPerShotDegrees)
            {
                InvalidateCurrent(player, session, "слишком большое движение прицела; повторите магазин неподвижно");
                session.PreviousYaw = yaw;
                session.PreviousPitch = pitch;
                session.BaselineYaw = yaw;
                session.BaselinePitch = pitch;
                session.HasOrientation = true;
                session.LastShotTime = now;
                return;
            }

            float cumulativeYaw = Mathf.DeltaAngle(session.BaselineYaw, yaw);
            float cumulativePitch = Mathf.DeltaAngle(session.BaselinePitch, pitch);
            session.CurrentPattern.Add(new ShotRecord
            {
                Shot = session.CurrentPattern.Count,
                YawDelta = yawDelta,
                PitchDelta = pitchDelta,
                CumulativeYaw = cumulativeYaw,
                CumulativePitch = cumulativePitch
            });
            session.PreviousYaw = yaw;
            session.PreviousPitch = pitch;
            session.LastShotTime = now;

            if (session.CurrentPattern.Count >= config.ShotsPerPattern)
            {
                CompletePattern(player, session);
            }
        }

        private void CompletePattern(BasePlayer player, CaptureSession session)
        {
            session.Patterns.Add(new PatternRecord
            {
                Pattern = session.Patterns.Count,
                Shots = new List<ShotRecord>(session.CurrentPattern)
            });
            session.CurrentPattern.Clear();
            session.HasOrientation = false;
            session.LastShotTime = -1.0f;
            SaveExport(session);

            if (session.Patterns.Count >= session.RequestedPatterns)
            {
                SendReply(player, $"Сбор завершён: {session.Patterns.Count} магазинов. JSON сохранён в oxide/data/RecoilSampler_{player.userID}.json.");
                sessions.Remove(player.userID);
                return;
            }

            SendReply(player, $"Магазин {session.Patterns.Count}/{session.RequestedPatterns} принят. Перезарядитесь и повторите без движения мыши.");
        }

        private void InvalidateCurrent(BasePlayer player, CaptureSession session, string reason)
        {
            if (session.CurrentPattern.Count > 0 && !session.WarnedAboutFilter)
            {
                SendReply(player, $"Текущий магазин отброшен: {reason}.");
                session.WarnedAboutFilter = true;
            }

            session.CurrentPattern.Clear();
            session.HasOrientation = false;
            session.LastShotTime = -1.0f;
        }

        private void SampleActivePlayers()
        {
            // Sampling keeps a future extension point for pre-shot eye angles.
            // The hook currently records the server's eye rotation at fire time.
            foreach (ulong userId in sessions.Keys.ToList())
            {
                if (BasePlayer.FindByID(userId) == null)
                {
                    sessions.Remove(userId);
                }
            }
        }

        #endregion

        #region Export and statistics

        private void SaveExport(CaptureSession session)
        {
            ExportFile export = BuildExport(session);
            string fileName = $"{DataFileName}_{session.UserId}";
            Interface.Oxide.DataFileSystem.WriteObject(fileName, export);
        }

        private ExportFile BuildExport(CaptureSession session)
        {
            ExportFile export = new ExportFile
            {
                Patterns = session.Patterns.Count,
                ShotsPerPattern = config.ShotsPerPattern,
                CreatedUtc = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture)
            };

            for (int shot = 0; shot < config.ShotsPerPattern; shot++)
            {
                List<ShotRecord> records = session.Patterns
                    .Where(pattern => pattern.Shots.Count > shot)
                    .Select(pattern => pattern.Shots[shot])
                    .ToList();
                if (records.Count == 0) continue;

                float[] yaw = records.Select(record => record.YawDelta).ToArray();
                float[] pitch = records.Select(record => record.PitchDelta).ToArray();
                export.Shots.Add(new ShotStatistics
                {
                    Shot = shot,
                    Samples = records.Count,
                    MeanYaw = yaw.Average(),
                    MedianYaw = Percentile(yaw, 0.5f),
                    P10Yaw = Percentile(yaw, 0.1f),
                    P90Yaw = Percentile(yaw, 0.9f),
                    MeanPitch = pitch.Average(),
                    MedianPitch = Percentile(pitch, 0.5f),
                    P10Pitch = Percentile(pitch, 0.1f),
                    P90Pitch = Percentile(pitch, 0.9f),
                    MeanCumulativeYaw = records.Average(record => record.CumulativeYaw),
                    MeanCumulativePitch = records.Average(record => record.CumulativePitch)
                });

                export.MostProbableTable.Add(new MostProbableShot
                {
                    Shot = shot,
                    Yaw = Percentile(yaw, 0.5f),
                    Pitch = Percentile(pitch, 0.5f),
                    CumulativeYaw = Percentile(records.Select(record => record.CumulativeYaw).ToArray(), 0.5f),
                    CumulativePitch = Percentile(records.Select(record => record.CumulativePitch).ToArray(), 0.5f)
                });
            }

            return export;
        }

        private static float Percentile(float[] values, float percentile)
        {
            if (values == null || values.Length == 0) return 0.0f;
            Array.Sort(values);
            float index = (values.Length - 1) * Mathf.Clamp01(percentile);
            int lower = Mathf.FloorToInt(index);
            int upper = Mathf.Min(lower + 1, values.Length - 1);
            float fraction = index - lower;
            return Mathf.Lerp(values[lower], values[upper], fraction);
        }

        #endregion

        #region God-mode item protection

        private void ToggleGodModeProtection(BasePlayer player, string requestedState)
        {
            bool enabled = storedData.GodModeUsers.Contains(player.userID);
            if (!string.IsNullOrEmpty(requestedState))
            {
                if (requestedState.Equals("on", StringComparison.OrdinalIgnoreCase) || requestedState == "1") enabled = false;
                if (requestedState.Equals("off", StringComparison.OrdinalIgnoreCase) || requestedState == "0") enabled = true;
            }

            if (enabled) storedData.GodModeUsers.Remove(player.userID);
            else storedData.GodModeUsers.Add(player.userID);
            SaveData();
            SendReply(player, enabled ? "Защита износа выключена." : "Защита износа включена для админского godmode.");
        }

        private void OnLoseCondition(Item item, ref float amount)
        {
            if (amount <= 0.0f || item == null) return;
            BasePlayer owner = item.GetOwnerPlayer();
            if (owner != null && IsGodProtected(owner)) amount = 0.0f;
        }

        private bool IsGodProtected(BasePlayer player)
        {
            return player != null && player.IsAdmin && storedData.GodModeUsers.Contains(player.userID);
        }

        #endregion

        #region Helpers

        private bool IsAdmin(BasePlayer player)
        {
            return player != null && (player.IsAdmin || permission.UserHasPermission(player.UserIDString, AdminPermission));
        }

        private static bool IsCrouched(BasePlayer player)
        {
            return player != null && player.modelState != null &&
                player.modelState.ducked;
        }

        private static bool HasWeaponModules(BaseProjectile weapon)
        {
            Item item = weapon?.GetItem();
            return item?.contents?.itemList != null && item.contents.itemList.Count > 0;
        }

        private bool IsTargetWeapon(BaseProjectile weapon)
        {
            if (weapon == null) return false;

            Item item = weapon.GetItem();
            string itemShortname = item?.info?.shortname;
            if (!string.IsNullOrEmpty(itemShortname))
            {
                return string.Equals(itemShortname, config.WeaponShortname, StringComparison.OrdinalIgnoreCase);
            }

            string prefab = weapon.ShortPrefabName ?? string.Empty;
            return string.Equals(prefab, config.WeaponShortname, StringComparison.OrdinalIgnoreCase) ||
                string.Equals(prefab, config.WeaponShortname + ".entity", StringComparison.OrdinalIgnoreCase);
        }

        private static float NormalizeAngle(float angle)
        {
            while (angle > 180.0f) angle -= 360.0f;
            while (angle < -180.0f) angle += 360.0f;
            return angle;
        }

        #endregion
    }
}
