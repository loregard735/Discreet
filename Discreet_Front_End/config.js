// Load config when page opens
window.addEventListener("load", loadConfig);

let configLoaded = false;

function showStatus(message) {
  const status = document.getElementById("configStatus");
  if (status) status.textContent = message;
}

async function failOnErrorStatus(response) {
  if (response.ok) return response;
  const reason = await response.text().catch(() => "");
  throw new Error(reason || `HTTP ${response.status}`);
}


function loadConfig() {

  fetch("/getConfig")
    .then(failOnErrorStatus)
    .then(response => response.json())
    .then(data => {

      document.getElementById("ssid").value =
        data.ssid || "";

      document.getElementById("password").value =
        data.password || "";

      document.getElementById("Kp").value =
        data.Kp || 0;

      document.getElementById("Ki").value =
        data.Ki || 0;

      document.getElementById("Kd").value =
        data.Kd || 0;

      document.getElementById("shotBoost").value =
        data.shotBoost ?? 5;

      document.getElementById("shotBoostSecs").value =
        data.shotBoostSecs ?? 25;

      document.getElementById("shotBoostLeadSecs").value =
        data.shotBoostLeadSecs ?? 5;

      document.getElementById("setpoint").value =
        data.setpoint || 0;

      document.getElementById("offset").value =
        data.offset || 0;

      document.getElementById("targetweight").value =
        data.targetWeight ?? 36;
		
	  document.getElementById("weightOffset").value =
        data.weightOffset || 2;

      document.getElementById("steamSetpoint").value =
        data.steamSetpoint || 0;

      document.getElementById("PIDonly").checked =
        data.PIDonly || false;

      document.getElementById("weightStop").checked =
        data.weightStop ?? true;

      document.getElementById("bleScale").checked =
        data.bleScale ?? true;

      document.getElementById("bluetoothOnlyAfterS").value =
        data.bluetoothOnlyAfterS ?? 0;

      configLoaded = true;
      document.getElementById("saveButton").disabled = false;
      showStatus("");

    })
    .catch(error => {
      console.log("Config load failed:", error);
      showStatus(`Could not load the configuration: ${error.message}. Reload the page to try again; saving is off until it loads.`);
    });

}


function saveConfig() {

  if (!configLoaded) return;

  let config = {

    ssid: document.getElementById("ssid").value,

    password: document.getElementById("password").value,

    Kp: Number(
      document.getElementById("Kp").value
    ),

    Ki: Number(
      document.getElementById("Ki").value
    ),

    Kd: Number(
      document.getElementById("Kd").value
    ),

    shotBoost: Number(
      document.getElementById("shotBoost").value
    ),

    shotBoostSecs: Number(
      document.getElementById("shotBoostSecs").value
    ),

    shotBoostLeadSecs: Number(
      document.getElementById("shotBoostLeadSecs").value
    ),

    setpoint: Number(
      document.getElementById("setpoint").value
    ),

    offset: Number(
      document.getElementById("offset").value
    ),

    targetWeight: Number(
      document.getElementById("targetweight").value
    ),
    
	weightOffset: Number(
      document.getElementById("weightOffset").value
    ),

    steamSetpoint: Number(
      document.getElementById("steamSetpoint").value
    ),

    PIDonly: document.getElementById("PIDonly").checked,

    weightStop: document.getElementById("weightStop").checked,

    bleScale: document.getElementById("bleScale").checked,

    bluetoothOnlyAfterS: Math.trunc(
      Number(document.getElementById("bluetoothOnlyAfterS").value)
    ) || 0

  };


  fetch("/saveConfig", {

    method: "POST",

    headers: {
      "Content-Type": "application/json"
    },

    body: JSON.stringify(config)

  })
  .then(failOnErrorStatus)
  .then(() => {
    console.log("Config saved");
    showStatus("");
    alert("Configuration Saved");
  })
  .catch(error => {
    console.log("Save failed:", error);
    showStatus(`Save failed: ${error.message}`);
    alert(`Save Failed: ${error.message}`);
  });

}