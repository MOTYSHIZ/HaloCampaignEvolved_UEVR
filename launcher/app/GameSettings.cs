using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Linq;
using System.Windows;
using System.Windows.Controls;

namespace HaloCEVR {
    // One row of the Game Settings tab: a key of UEVR's config.txt. From praydog's uevr-frontend.
    class GameSetting : INotifyPropertyChanged {
        static readonly Dictionary<string, (string Tooltip, Dictionary<string, string> Choices)> Known = new() {
            ["VR_RenderingMethod"] = (
                "Native Stereo: The default, most performant, and best looking rendering method (when it works). Runs through the native UE stereo pipeline. Can cause rendering bugs or crashes on some games.\n" +
                "Synced Sequential: A form of AFR. Can fix many rendering bugs. It is fully synchronized with none of the usual AFR artifacts. Causes TAA/temporal effect ghosting.\n" +
                "Alternating/AFR: The most basic form of AFR with all of the usual desync/artifacts. Should generally not be used unless the other two are causing issues.\n" +
                "Mono: One view shown to both eyes, for roughly one eye's cost. No stereo depth.\n" +
                "Alternate Frame Warping (AFW): PureDark's method. Needs DirectX 12 and the game's upscaler set to DLSS; when it cannot run, the game renders Native Stereo.",
                // The numbers are our UEVR backend's own; stock UEVR knows only 0 to 2.
                new() { ["0"] = "Native Stereo", ["1"] = "Synced Sequential", ["2"] = "Alternating/AFR", ["3"] = "Mono", ["4"] = "Alternate Frame Warping" }),
            ["VR_SyncedSequentialMethod"] = (
                "Requires \"Synced Sequential\" rendering to be enabled.\n" +
                "Skip Tick: Skips the engine tick on the next frame. Usually works well but sometimes causes issues.\n" +
                "Skip Draw: Skips the viewport draw on the next frame. Works with least issues but particle effects can play slower in some cases.",
                new() { ["0"] = "Skip Tick", ["1"] = "Skip Draw" }),
        };

        readonly Action<GameSetting> m_changed;
        string m_value, m_inForce;

        public string Key { get; }
        public string? Tooltip { get; }
        public Dictionary<string, string>? Choices { get; }

        public string Value {
            get => m_value;
            set {
                // A ComboBox hands over null while its row is being rebuilt; that is not a choice.
                if (value == null || value == m_value || value.IndexOfAny(new[] { '\r', '\n' }) >= 0) {
                    return;
                }

                m_value = value;
                PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Value)));
                PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ValueAsBool)));

                // An empty box is not saved: UEVR has no empty settings, and the player may only be about to type the new one.
                if (!string.IsNullOrWhiteSpace(value)) {
                    m_inForce = value;
                    m_changed(this);
                }
            }
        }

        // For a box left empty: shows the value that is still in force.
        public void RestoreIfEmpty() {
            if (string.IsNullOrWhiteSpace(m_value)) {
                Value = m_inForce;
            }
        }

        public bool ValueAsBool {
            get => IsTrue(m_value);
            set => Value = value ? "true" : "false";
        }

        public bool IsBool => IsTrue(m_value) || m_value.Equals("false", StringComparison.OrdinalIgnoreCase);

        static bool IsTrue(string value) => value.Equals("true", StringComparison.OrdinalIgnoreCase);

        public event PropertyChangedEventHandler? PropertyChanged;

        public GameSetting(string key, string value, Action<GameSetting> changed) {
            Key = key;
            m_value = m_inForce = value;
            m_changed = changed;

            if (Known.TryGetValue(key, out var known)) {
                Tooltip = known.Tooltip;
                Choices = new Dictionary<string, string>(known.Choices);
                Choices.TryAdd(value, value); // a value this list has no name for stays visible and selected
            }
        }

        public static List<GameSetting> From(Dictionary<string, string> config, Action<GameSetting> changed) =>
            config.Where(kv => kv.Value.Length > 0).OrderBy(kv => kv.Key, StringComparer.Ordinal).Select(kv => new GameSetting(kv.Key, kv.Value, changed)).ToList();
    }

    public class GameSettingTemplateSelector : DataTemplateSelector {
        public DataTemplate? ComboBoxTemplate { get; set; }
        public DataTemplate? TextBoxTemplate { get; set; }
        public DataTemplate? CheckBoxTemplate { get; set; }

        public override DataTemplate? SelectTemplate(object item, DependencyObject container) =>
            item is not GameSetting setting ? null : setting.Choices != null ? ComboBoxTemplate : setting.IsBool ? CheckBoxTemplate : TextBoxTemplate;
    }
}
