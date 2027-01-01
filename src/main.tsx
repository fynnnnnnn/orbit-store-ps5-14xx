import { createRoot } from "react-dom/client";
import App from "./App";
import { loadLanguage } from "./i18n";
import { preloadStartup } from "./useOrbit";
import "./styles.css";
import "./interfaces/interfaces.css";
// Kick off IndexedDB catalog snapshot + /api/v1/bootstrap in parallel with i18n
// so non-English locale chunks never delay the initial handshake or cached render.
preloadStartup();
void loadLanguage().then(() =>
  createRoot(document.getElementById("root")!).render(<App />),
);
