using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Windows.Forms.DataVisualization.Charting;
using Microsoft.Data.Sqlite;
using MQTTnet;
using MQTTnet.Server;

namespace MonitorProstora;

public partial class Form1 : Form
{
    record Merenje(string glas, double temp, double vlaznost,
                   double pritisak, double iaq, int tacnost, int alarm);

    record Red(DateTime Vreme, string Glas, double Temp, double Vlaznost,
               double Pritisak, double Iaq, int Tacnost, int Alarm);

    static readonly CultureInfo Inv = CultureInfo.InvariantCulture;
    const string Format = "yyyy-MM-dd HH:mm:ss";

    readonly string connStr =
        "Data Source=" + Path.Combine(AppContext.BaseDirectory, "monitor.db");

    readonly Label lblPodaci = new()
    {
        Dock = DockStyle.Fill,
        Font = new Font("Segoe UI", 12),
        Text = "Čekam podatke sa ESP32..."
    };
    readonly DateTimePicker dtpOd = new()
    {
        Format = DateTimePickerFormat.Custom,
        CustomFormat = "dd.MM.yyyy HH:mm",
        Width = 160,
        Value = DateTime.Today
    };
    readonly DateTimePicker dtpDo = new()
    {
        Format = DateTimePickerFormat.Custom,
        CustomFormat = "dd.MM.yyyy HH:mm",
        Width = 160,
        Value = DateTime.Today.AddDays(1)
    };
    readonly Button btnPrikazi = new() { Text = "Prikaži", Width = 90, Height = 30 };
    readonly Button btnIzvezi = new() { Text = "Izvezi izveštaj", Width = 130, Height = 30 };
    readonly Chart chartVazduh = new() { Dock = DockStyle.Fill };
    readonly Chart chartGlas = new() { Dock = DockStyle.Fill };
    readonly NotifyIcon obavestenje = new() { Icon = SystemIcons.Warning, Visible = true };

    MqttServer? server;
    bool alarmAktivan;

    public Form1()
    {
        InitializeComponent();
        Text = "Monitor prostora";
        ClientSize = new Size(1100, 700);

        var glavni = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 3 };
        glavni.RowStyles.Add(new RowStyle(SizeType.Absolute, 130));
        glavni.RowStyles.Add(new RowStyle(SizeType.Absolute, 45));
        glavni.RowStyles.Add(new RowStyle(SizeType.Percent, 100));

        var traka = new FlowLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(5) };
        traka.Controls.Add(new Label { Text = "Od:", AutoSize = true, Margin = new Padding(3, 8, 3, 0) });
        traka.Controls.Add(dtpOd);
        traka.Controls.Add(new Label { Text = "Do:", AutoSize = true, Margin = new Padding(10, 8, 3, 0) });
        traka.Controls.Add(dtpDo);
        traka.Controls.Add(btnPrikazi);
        traka.Controls.Add(btnIzvezi);

        var grafikoni = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2, RowCount = 1 };
        grafikoni.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 70));
        grafikoni.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 30));
        grafikoni.Controls.Add(chartVazduh, 0, 0);
        grafikoni.Controls.Add(chartGlas, 1, 0);

        glavni.Controls.Add(lblPodaci, 0, 0);
        glavni.Controls.Add(traka, 0, 1);
        glavni.Controls.Add(grafikoni, 0, 2);
        Controls.Add(glavni);

        PodesiGrafikone();
        NapraviBazu();

        btnPrikazi.Click += (s, e) => Prikazi();
        btnIzvezi.Click += (s, e) => Izvezi();
        Load += async (s, e) =>
        {
            await PokreniBroker();
            Prikazi();
        };
        FormClosed += (s, e) => obavestenje.Dispose();
    }

    void NapraviBazu()
    {
        using var con = new SqliteConnection(connStr);
        con.Open();
        using var cmd = con.CreateCommand();
        cmd.CommandText =
            "CREATE TABLE IF NOT EXISTS merenja (" +
            "vreme TEXT NOT NULL, glas TEXT, temp REAL, vlaznost REAL, " +
            "pritisak REAL, iaq REAL, tacnost INTEGER, alarm INTEGER);" +
            "CREATE INDEX IF NOT EXISTS ix_vreme ON merenja(vreme);";
        cmd.ExecuteNonQuery();
    }

    void Upisi(Merenje m)
    {
        using var con = new SqliteConnection(connStr);
        con.Open();
        using var cmd = con.CreateCommand();
        cmd.CommandText =
            "INSERT INTO merenja VALUES ($v, $g, $t, $h, $p, $i, $a, $al)";
        cmd.Parameters.AddWithValue("$v", DateTime.Now.ToString(Format, Inv));
        cmd.Parameters.AddWithValue("$g", m.glas);
        cmd.Parameters.AddWithValue("$t", m.temp);
        cmd.Parameters.AddWithValue("$h", m.vlaznost);
        cmd.Parameters.AddWithValue("$p", m.pritisak);
        cmd.Parameters.AddWithValue("$i", m.iaq);
        cmd.Parameters.AddWithValue("$a", m.tacnost);
        cmd.Parameters.AddWithValue("$al", m.alarm);
        cmd.ExecuteNonQuery();
    }

    List<Red> UcitajInterval()
    {
        var lista = new List<Red>();
        using var con = new SqliteConnection(connStr);
        con.Open();
        using var cmd = con.CreateCommand();
        cmd.CommandText =
            "SELECT vreme, glas, temp, vlaznost, pritisak, iaq, tacnost, alarm " +
            "FROM merenja WHERE vreme BETWEEN $od AND $do ORDER BY vreme";
        cmd.Parameters.AddWithValue("$od", dtpOd.Value.ToString(Format, Inv));
        cmd.Parameters.AddWithValue("$do", dtpDo.Value.ToString(Format, Inv));
        using var r = cmd.ExecuteReader();
        while (r.Read())
        {
            lista.Add(new Red(
                DateTime.ParseExact(r.GetString(0), Format, Inv),
                r.IsDBNull(1) ? "" : r.GetString(1),
                r.GetDouble(2), r.GetDouble(3), r.GetDouble(4), r.GetDouble(5),
                r.GetInt32(6), r.GetInt32(7)));
        }
        return lista;
    }

    async Task PokreniBroker()
    {
        var opcije = new MqttServerOptionsBuilder()
            .WithDefaultEndpoint()
            .WithDefaultEndpointPort(1883)
            .Build();
        server = new MqttServerFactory().CreateMqttServer(opcije);

        server.InterceptingPublishAsync += e =>
        {
            try
            {
                var m = JsonSerializer.Deserialize<Merenje>(
                    e.ApplicationMessage.ConvertPayloadToString());
                if (m != null) BeginInvoke(() => Primi(m));
            }
            catch (JsonException) { }
            return Task.CompletedTask;
        };

        await server.StartAsync();
    }

    void Primi(Merenje m)
    {
        Upisi(m);

        string iaq = m.tacnost == 0 ? "stabilizacija" : m.iaq.ToString("0");
        lblPodaci.Text =
            $"Govor: {m.glas}\n" +
            $"Temperatura: {m.temp:0.0} °C     Vlažnost: {m.vlaznost:0.0} %     " +
            $"Pritisak: {m.pritisak:0.0} hPa\nIAQ: {iaq}";

        bool alarm = m.alarm == 1;
        BackColor = alarm ? Color.MistyRose : SystemColors.Control;
        if (alarm && !alarmAktivan)
            obavestenje.ShowBalloonTip(5000, "Loš vazduh", "Provetrite prostoriju.", ToolTipIcon.Warning);
        alarmAktivan = alarm;
    }

    void PodesiGrafikone()
    {
        chartVazduh.ChartAreas.Add(new ChartArea("a"));
        chartVazduh.Legends.Add(new Legend("l"));
        chartVazduh.Titles.Add("Kvalitet vazduha, temperatura i vlažnost");
        chartVazduh.ChartAreas[0].AxisX.LabelStyle.Format = "dd.MM HH:mm";
        chartVazduh.ChartAreas[0].AxisY.Title = "IAQ";
        chartVazduh.ChartAreas[0].AxisY2.Title = "°C / %";

        chartGlas.ChartAreas.Add(new ChartArea("a"));
        chartGlas.Titles.Add("Zastupljenost glasa");
    }

    static Series NovaSerija(string ime, Color boja, AxisType osa)
    {
        return new Series(ime)
        {
            ChartType = SeriesChartType.Line,
            XValueType = ChartValueType.DateTime,
            YAxisType = osa,
            Color = boja,
            BorderWidth = 2
        };
    }

    void Prikazi()
    {
        var redovi = UcitajInterval();

        chartVazduh.Series.Clear();
        chartGlas.Series.Clear();

        var iaq = NovaSerija("IAQ", Color.Firebrick, AxisType.Primary);
        var temp = NovaSerija("Temperatura (°C)", Color.DarkOrange, AxisType.Secondary);
        var vlaz = NovaSerija("Vlažnost (%)", Color.SteelBlue, AxisType.Secondary);

        int korak = Math.Max(1, redovi.Count / 2000);
        for (int i = 0; i < redovi.Count; i += korak)
        {
            var r = redovi[i];
            if (r.Tacnost > 0) iaq.Points.AddXY(r.Vreme, r.Iaq);
            temp.Points.AddXY(r.Vreme, r.Temp);
            vlaz.Points.AddXY(r.Vreme, r.Vlaznost);
        }
        chartVazduh.Series.Add(iaq);
        chartVazduh.Series.Add(temp);
        chartVazduh.Series.Add(vlaz);
        chartVazduh.ChartAreas[0].AxisY2.Enabled = AxisEnabled.True;

        var glas = new Series("Glas") { ChartType = SeriesChartType.Column, IsValueShownAsLabel = true };
        foreach (var g in redovi.GroupBy(r => r.Glas).OrderBy(g => g.Key))
            glas.Points.AddXY(g.Key, g.Count());
        chartGlas.Series.Add(glas);
    }

    static int BrojAlarma(List<Red> redovi)
    {
        int broj = 0, prethodni = 0;
        foreach (var r in redovi)
        {
            if (r.Alarm == 1 && prethodni == 0) broj++;
            prethodni = r.Alarm;
        }
        return broj;
    }

    string NapraviTekst(List<Red> redovi)
    {
        var sb = new StringBuilder();
        sb.AppendLine("IZVEŠTAJ O STANJU PROSTORA");
        sb.AppendLine($"Interval: {dtpOd.Value:dd.MM.yyyy. HH:mm} do {dtpDo.Value:dd.MM.yyyy. HH:mm}");
        sb.AppendLine($"Broj merenja: {redovi.Count}");
        sb.AppendLine();

        sb.AppendLine("Glas (udeo merenja):");
        foreach (var g in redovi.GroupBy(r => r.Glas).OrderBy(g => g.Key))
            sb.AppendLine($"  {g.Key}: {100.0 * g.Count() / redovi.Count:0.0} %");
        sb.AppendLine();

        sb.AppendLine($"Temperatura: prosek {redovi.Average(r => r.Temp):0.0} °C, " +
                      $"najniža {redovi.Min(r => r.Temp):0.0}, najviša {redovi.Max(r => r.Temp):0.0}");
        sb.AppendLine($"Vlažnost: prosek {redovi.Average(r => r.Vlaznost):0.0} %, " +
                      $"najniža {redovi.Min(r => r.Vlaznost):0.0}, najviša {redovi.Max(r => r.Vlaznost):0.0}");

        var vazna = redovi.Where(r => r.Tacnost > 0).ToList();
        if (vazna.Count > 0)
        {
            sb.AppendLine($"IAQ: prosek {vazna.Average(r => r.Iaq):0}, najviši {vazna.Max(r => r.Iaq):0}");
            sb.AppendLine("Vreme u zonama vazduha:");
            sb.AppendLine($"  dobar (do 100): {100.0 * vazna.Count(r => r.Iaq <= 100) / vazna.Count:0.0} %");
            sb.AppendLine($"  zagađen (101 do 200): {100.0 * vazna.Count(r => r.Iaq > 100 && r.Iaq <= 200) / vazna.Count:0.0} %");
            sb.AppendLine($"  loš (iznad 200): {100.0 * vazna.Count(r => r.Iaq > 200) / vazna.Count:0.0} %");
        }
        else
        {
            sb.AppendLine("IAQ: nema pouzdanih merenja u ovom intervalu.");
        }
        sb.AppendLine();
        sb.AppendLine($"Broj alarma: {BrojAlarma(redovi)}");
        return sb.ToString();
    }

    void Izvezi()
    {
        Prikazi();
        var redovi = UcitajInterval();
        if (redovi.Count == 0)
        {
            MessageBox.Show("U izabranom intervalu nema merenja.");
            return;
        }

        using var dlg = new SaveFileDialog
        {
            Filter = "Izveštaj (*.txt)|*.txt",
            FileName = $"izvestaj_{DateTime.Now:yyyyMMdd_HHmm}"
        };
        if (dlg.ShowDialog() != DialogResult.OK) return;

        string baza = Path.ChangeExtension(dlg.FileName, null);
        File.WriteAllText(baza + ".txt", NapraviTekst(redovi), Encoding.UTF8);

        var csv = new List<string> { "vreme,glas,temp,vlaznost,pritisak,iaq,tacnost,alarm" };
        csv.AddRange(redovi.Select(r => string.Join(",",
            r.Vreme.ToString(Format, Inv), r.Glas,
            r.Temp.ToString(Inv), r.Vlaznost.ToString(Inv), r.Pritisak.ToString(Inv),
            r.Iaq.ToString(Inv), r.Tacnost, r.Alarm)));
        File.WriteAllLines(baza + ".csv", csv, Encoding.UTF8);

        chartVazduh.SaveImage(baza + "_grafikon.png", ChartImageFormat.Png);

        MessageBox.Show("Sačuvano:\n" + baza + ".txt\n" + baza + ".csv\n" + baza + "_grafikon.png");
    }
}