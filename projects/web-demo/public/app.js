// The page talks to Vela with fetch(); Vela answers JSON.
async function showVisits() {
  const reply = await fetch("/api/visits");
  const data = await reply.json();
  document.getElementById("visits").textContent =
    "Vela says this page has been asked " + data.visits + " time(s).";
}

async function shout() {
  const words = document.getElementById("words").value;
  const reply = await fetch("/api/shout", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ words: words })
  });
  const data = await reply.json();
  document.getElementById("answer").textContent = data.shouted;
}

document.getElementById("shout").addEventListener("click", shout);
showVisits();
