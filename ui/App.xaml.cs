using System;
using Application = System.Windows.Application;
using MessageBox = System.Windows.MessageBox;
using StartupEventArgs = System.Windows.StartupEventArgs;

namespace AudioMasterPro
{
    public partial class App : Application
    {
        private System.Threading.Mutex single;

        protected override void OnStartup(StartupEventArgs e)
        {
            single = new System.Threading.Mutex(true, "AudioMasterPro.UI", out bool first);
            if (!first)
            {
                MessageBox.Show("AudioMaster Pro уже запущен (см. значок в системном трее).", "AudioMaster Pro");
                Environment.Exit(0);
            }
            DispatcherUnhandledException += (s, a) =>
            {
                Store.Log(a.Exception.ToString());
                MessageBox.Show(a.Exception.Message, "AudioMaster Pro");
                a.Handled = true;
            };
            base.OnStartup(e);
        }
    }
}
