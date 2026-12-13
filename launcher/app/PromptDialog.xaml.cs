using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

namespace HaloCEVR {
    // The launcher's one dialog: a heading, a text, up to one tick box, and the choices. Escape or Alt+F4 is the last
    // choice, so the last one is always the one that does nothing.
    public partial class PromptDialog : Window {
        int m_choice;

        PromptDialog() => InitializeComponent();

        // The index of the button pressed. `option` is a tick box's text; its state comes back in `ticked`.
        public static int Show(Window owner, string heading, string text, string[] buttons, string? option, ref bool ticked) {
            var dialog = new PromptDialog { Owner = owner.IsVisible ? owner : null, m_choice = buttons.Length - 1 };
            dialog.m_heading.Text = heading;
            dialog.m_text.Text = text;

            if (option != null) {
                dialog.m_optionText.Text = option;
                dialog.m_option.IsChecked = ticked;
                dialog.m_option.Visibility = Visibility.Visible;
            }

            for (int i = 0; i < buttons.Length; ++i) {
                int index = i;
                var button = new Button {
                    Content = buttons[i], Style = (Style)owner.FindResource("PlainButton"), Margin = new Thickness(0, 0, 8, 0),
                    IsDefault = i == 0, IsCancel = i == buttons.Length - 1 && i > 0,
                };

                if (i == 0) {
                    button.Background = (Brush)owner.FindResource("BrandBlueDeepBrush");
                }

                button.Click += (_, _) => { dialog.m_choice = index; dialog.Close(); };
                dialog.m_buttons.Children.Add(button);
            }

            dialog.ShowDialog();
            ticked = dialog.m_option.IsChecked == true;
            return dialog.m_choice;
        }

        public static int Show(Window owner, string heading, string text, params string[] buttons) {
            bool ticked = false;
            return Show(owner, heading, text, buttons.Length == 0 ? new[] { "OK" } : buttons, null, ref ticked);
        }

        void Window_MouseLeftButtonDown(object sender, MouseButtonEventArgs e) {
            if (e.OriginalSource is not Button) {
                DragMove();
            }
        }
    }
}
