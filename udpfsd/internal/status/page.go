package status

import (
	"html/template"
	"net/http"
	"path"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/internal/logging"
	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

// console is one row of the consoles table.
type console struct {
	udpfsd2.SessionInfo
	Game, Cards           string
	Age                   time.Duration
	Milliseconds, Percent float64
}

// consoleFor picks the game (the first file outside VMC) and the cards from the files a session holds.
func consoleFor(s udpfsd2.SessionInfo) console {
	c := console{
		SessionInfo:  s,
		Age:          time.Since(s.Started).Truncate(time.Second),
		Milliseconds: float64(s.RTT) / float64(time.Millisecond),
		Percent:      s.Loss * 100,
	}
	var cards []string
	for _, file := range s.Files {
		file = strings.ReplaceAll(file, `\`, "/")
		if strings.EqualFold(path.Base(path.Dir(file)), "VMC") {
			cards = append(cards, path.Base(file))
		} else if c.Game == "" {
			c.Game = path.Base(file)
		}
	}
	c.Cards = strings.Join(cards, ", ")
	return c
}

// render writes the page with msg on top.
func (cfg Config) render(w http.ResponseWriter, code int, msg string) {
	cards, err := cfg.Cards.Cards()
	if err != nil {
		http.Error(w, "Cannot list memory cards", http.StatusInternalServerError)
		return
	}
	data := struct {
		Message  string
		V2       bool
		Consoles []console
		Cards    []fs.Card
	}{Message: msg, V2: cfg.Sessions != nil, Cards: cards}
	if data.V2 {
		for _, s := range cfg.Sessions() {
			data.Consoles = append(data.Consoles, consoleFor(s))
		}
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.WriteHeader(code)
	if err := page.Execute(w, data); err != nil {
		logging.Component("http").Warn("can't write the status page", "err", err)
	}
}

var page = template.Must(template.New("status").Parse(`<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>udpfsd status</title>
<style>
body { font: 1rem/1.5 system-ui, sans-serif; max-width: 72rem; margin: auto; padding: 1rem; color: #172838 }
h2 { margin-top: 2rem }
div { overflow-x: auto }
table { width: 100%; border-collapse: collapse; text-align: left }
th, td { padding: .6rem; border-bottom: 1px solid #ccd6df }
thead, p[role] { background: #edf4fa }
p[role] { padding: .8rem }
form { display: inline }
button { padding: .3rem .8rem }
.version { padding-left: 2rem; font-family: monospace }
</style>
</head>
<body>
<h1>udpfsd status</h1>
{{if .Message}}<p role="status">{{.Message}}</p>{{end}}
<h2>Consoles</h2>
{{if .V2}}
<div><table>
<thead><tr><th>MAC</th><th>Address</th><th>Game</th><th>Card</th><th>Connected for</th><th>RTT (ms)</th><th>Retransmits</th><th>Loss</th></tr></thead>
<tbody>
{{range .Consoles}}
<tr><td>{{.Device}}</td><td>{{.Addr}}</td><td>{{.Game}}</td><td>{{.Cards}}</td><td>{{.Age}}</td>
<td>{{printf "%.2f" .Milliseconds}}</td><td>{{.Retransmits}}</td><td>{{printf "%.2f" .Percent}}%</td></tr>
{{else}}<tr><td colspan="8">No consoles connected.</td></tr>{{end}}
</tbody></table></div>
{{else}}<p>The console list needs the v2 server.</p>{{end}}
<h2>Cards</h2>
<div><table>
<thead><tr><th>Name</th><th>Size (bytes)</th><th>Last written (UTC)</th><th>In use</th></tr></thead>
<tbody>
{{range $card := .Cards}}
<tr><th scope="row">{{.Name}}</th><td>{{.Size}}</td><td>{{.ModTime.UTC.Format "2006-01-02 15:04:05"}}</td>
<td>{{if .Open}}Yes. Close the card to restore it.{{else}}No{{end}}</td></tr>
{{range .Versions}}
<tr><td class="version">{{.Name}}</td><td>{{.Size}}</td><td>{{.ModTime.UTC.Format "2006-01-02 15:04:05"}}</td>
<td><form method="post" action="/restore">
<input type="hidden" name="card" value="{{$card.Name}}">
<input type="hidden" name="version" value="{{.Name}}">
<button type="submit" {{if $card.Open}}disabled{{end}}>Restore</button>
</form></td></tr>
{{end}}
{{else}}<tr><td colspan="4">No memory cards found.</td></tr>{{end}}
</tbody></table></div>
</body></html>`))
