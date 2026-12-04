// === CAMBIO DE PESTAÑAS ===
function openTab(evt, tabName) {
    const tabContents = document.getElementsByClassName("tab-content");
    for (let i = 0; i < tabContents.length; i++) {
        tabContents[i].style.display = "none";
    }

    const tabButtons = document.getElementsByClassName("tab-button");
    for (let i = 0; i < tabButtons.length; i++) {
        tabButtons[i].className = tabButtons[i].className.replace(" active", "");
    }

    document.getElementById(tabName).style.display = "block";
    evt.currentTarget.className += " active";
    if (typeof pollData === 'function' && (tabName === 'tab1' || tabName === 'tab2')) pollData();
}

// === CONFIGURACIÓN DEL SISTEMA ===
document.addEventListener('DOMContentLoaded', () => {
    const loadBtn = document.getElementById('loadConfigBtn');
    const saveBtn = document.getElementById('saveConfigBtn');
    const statusDiv = document.getElementById('configStatus');

    if (loadBtn && saveBtn) {
        const configFields = [
            'num_batteries',
            'delay_between_batteries',
            'delay_between_cycle_battery',
            'battery_tcp_ip',
            'battery_tcp_port',
            'mqtt_broker_ip',
            'mqtt_broker_port',
            'cycles_interval_hours',
            'comm_alarm_failures',
            'cell_imbalance_mv',
            'cells_per_cycle',
            'mqtt_publish_interval_s',
            'soc_alarm_threshold',
            'mqtt_topic_base',
            'mqtt_discovery',
            'mqtt_discovery_prefix',
            'mqtt_discovery_celdas',
            'mqtt_user',
            'mqtt_password'
        ];

        function showConfigStatus(message, isError = false) {
            statusDiv.textContent = message;
            statusDiv.style.color = isError ? 'red' : 'green';
        }

        async function loadConfig() {
            try {
                const response = await fetch('/api/config');
                if (!response.ok) throw new Error(`HTTP error! status: ${response.status}`);
                const config = await response.json();

                configFields.forEach(field => {
                    const elem = document.getElementById(field);
                    if (elem) {
                        if (elem.type === 'checkbox') {
                            elem.checked = !!config[field];
                        } else {
                            elem.value = config[field] !== undefined ? config[field] : '';
                        }
                    }
                });
                const pw = document.getElementById('mqtt_password');
                if (pw) {
                    pw.value = '';
                    pw.placeholder = config.mqtt_password_set
                        ? '(guardada; dejar vacío para no cambiarla)'
                        : '(sin contraseña)';
                }
                showConfigStatus('✅ Configuración cargada correctamente.');
            } catch (error) {
                console.error('Error al cargar la configuración:', error);
                showConfigStatus('❌ Error al cargar la configuración: ' + error.message, true);
            }
        }

        async function saveConfig() {
            try {
                const config = {};
                configFields.forEach(field => {
                    const elem = document.getElementById(field);
                    if (elem) {
                        let value = elem.type === 'checkbox' ? elem.checked : elem.value;
                        if ([
                            'num_batteries',
                            'delay_between_batteries',
                            'delay_between_cycle_battery',
                            'battery_tcp_port',
                            'mqtt_broker_port'
                        ].includes(field)) {
                            value = parseInt(value, 10);
                            if (isNaN(value)) {
                                throw new Error(`El campo "${field}" debe ser un número válido.`);
                            }
                        }
                        if (['cycles_interval_hours', 'comm_alarm_failures', 'cell_imbalance_mv', 'cells_per_cycle', 'mqtt_publish_interval_s'].includes(field)) {
                            value = parseInt(value, 10);
                            if (isNaN(value)) throw new Error(`El campo "${field}" debe ser un número entero.`);
                        }
                        if (field === 'soc_alarm_threshold') {
                            value = parseFloat(value);
                            if (isNaN(value)) throw new Error('El umbral de SOC debe ser un número.');
                        }
                        config[field] = value;
                    }
                });

                const response = await fetch('/api/config', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify(config)
                });

                if (!response.ok) {
                    const err = await response.json().catch(() => ({}));
                    throw new Error(err.error || `HTTP error! status: ${response.status}`);
                }
                showConfigStatus('✅ Configuración guardada correctamente.');
                setTimeout(() => window.location.reload(), 1200);
            } catch (error) {
                console.error('Error al guardar la configuración:', error);
                showConfigStatus('❌ Error al salvar: ' + error.message, true);
            }
        }

        loadBtn.addEventListener('click', loadConfig);
        saveBtn.addEventListener('click', saveConfig);
        window.mePromise.then(me => { if (me.role === 'admin') loadConfig(); });
    }
});

// === MONITOREO MQTT ===
let mqttClient = null;
const batteryRawData = {}; // Almacena datos crudos de baterías
const batteryCellAlarms = {}; // Celdas en alarma por batería

function alarmHtml(v) {
    if (v === undefined || v === null) return '-';
    return v === 'OK'
        ? '<span style="color: #2e7d32;">OK</span>'
        : '<span style="color: #c62828; font-weight: bold;">' + v + '</span>';
}

function alarmSocHtml(bat) {
    if (bat.alarma_soc === undefined || bat.alarma_soc === null) return '-';
    const dev = (bat.desviacion_soc === undefined) ? '' : ` (${bat.desviacion_soc > 0 ? '+' : ''}${bat.desviacion_soc})`;
    return bat.alarma_soc === 'OK'
        ? `<span style="color: #2e7d32;">OK${dev}</span>`
        : `<span style="color: #c62828; font-weight: bold;">${bat.alarma_soc}${dev}</span>`;
}

function formatDuration(seconds) {
    const m = Math.max(0, Math.round(seconds / 60));
    const h = Math.floor(m / 60);
    return h > 0 ? `${h} h ${m % 60} min` : `${m} min`;
}

function updateCiclosStatus(c, now) {
    const el = document.getElementById('ciclosStatus');
    if (!el || !c) return;
    const pend = (c.pendientes && c.pendientes.length) ? c.pendientes : [];
    if (!c.verificadas) {
        el.innerHTML = `⏳ Leyendo y verificando los ciclos de las baterías${pend.length ? ' · pendientes: ' + pend.join(', ') : ''}...`;
        return;
    }
    const ago = now - c.ultima_lectura;
    const next = c.proxima_lectura - now;
    let txt = `🔄 Ciclos verificados hace ${formatDuration(ago)} (máximo: <b>${c.maximo}</b>) · próxima lectura en ${formatDuration(next)}`;
    if (pend.length) {
        txt += `<br><span style="color: #c62828;">⚠ Ciclos sin verificar en las baterías ${pend.join(', ')} (se reintenta en cada ciclo); el máximo es de ${c.verificadas}/${c.total}</span>`;
    }
    el.innerHTML = txt;
}

function setAlarmCell(id, v) {
    const el = document.getElementById(id);
    if (el) el.innerHTML = alarmHtml(v);
}

function val(v) { return (v === undefined || v === null) ? '-' : v; }

// Estado abreviado para las tablas (en MQTT sigue siendo Cargando/Descargando)
function estadoCorto(e) {
    if (!e) return '-';
    return ({ 'Cargando': 'Carga', 'Descargando': 'Descarga' })[e] || e;
}

function esc(t) {
    return String(t).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}

function updateSystemTable(data) {
    document.getElementById('sys_voltage').textContent = data.voltage || '-';
    document.getElementById('sys_current').textContent = data.corriente || '-';
    document.getElementById('sys_temp').textContent = data.temperatura || '-';
    document.getElementById('sys_soc').textContent = data.soc || '-';
    document.getElementById('sys_power').textContent = (data.potencia === undefined || data.potencia === null) ? '-' : data.potencia;
    document.getElementById('sys_energy').textContent = (data.energia === undefined || data.energia === null) ? '-' : data.energia;
    document.getElementById('sys_status').textContent = estadoCorto(data.estado);
    document.getElementById('sys_coulomb').textContent = val(data.capacidad_ah);
    document.getElementById('sys_soh').textContent = val(data.soh_min);
    document.getElementById('sys_deseq').textContent = val(data.desequilibrio_max_mv);
    document.getElementById('sys_cycle').textContent = data.cycle || '-';
    setAlarmCell('sys_alarm_v', data.alarma_voltage);
    setAlarmCell('sys_alarm_i', data.alarma_corriente);
    setAlarmCell('sys_alarm_t', data.alarma_temperatura);
    setAlarmCell('sys_alarm_s', data.alarma_soc);
    setAlarmCell('sys_alarm_d', data.alarma_desequilibrio);
    setAlarmCell('sys_alarm_b', data.alarma_bms);
    setAlarmCell('sys_alarm_c', data.alarma_comunicacion);
    setAlarmCell('sys_alarm_g', data.alarma_general);
}

function updateBatteryTable(data) {
    const tbody = document.getElementById('batteryTableBody');
    if (!tbody) return;

    tbody.innerHTML = '';

    if (!data || typeof data !== 'object') return;

    const sortedBatteries = Object.keys(data).sort((a, b) => {
        const numA = parseInt(a.replace('battery_', ''));
        const numB = parseInt(b.replace('battery_', ''));
        return numA - numB;
    });

    sortedBatteries.forEach(key => {
        const bat = data[key];
        if (!bat) return;

        const row = document.createElement('tr');
        row.innerHTML = `
            <td>${bat.no_battery || key}</td>
            <td>${bat.voltage || '-'}</td>
            <td>${bat.corriente || '-'}</td>
            <td>${bat.temperatura || '-'}</td>
            <td>${bat.soc || '-'}</td>
            <td>${(bat.potencia === undefined || bat.potencia === null) ? '-' : bat.potencia}</td>
            <td>${(bat.energia === undefined || bat.energia === null) ? '-' : bat.energia}</td>
            <td>${estadoCorto(bat.estado)}</td>
            <td>${val(bat.capacidad_ah)}</td>
            <td>${(bat.cycle === undefined || bat.cycle === null) ? '-' : bat.cycle}</td>
            <td>${val(bat.soh)}</td>
            <td class="nowrap">${(bat.desequilibrio_mv === undefined || bat.desequilibrio_mv === null) ? '-' : bat.desequilibrio_mv + ' (c' + bat.celda_min + '↓ c' + bat.celda_max + '↑)'}</td>
            <td>${alarmHtml(bat.alarma_voltage)}</td>
            <td>${alarmHtml(bat.alarma_corriente)}</td>
            <td>${alarmHtml(bat.alarma_temperatura)}</td>
            <td class="nowrap">${alarmSocHtml(bat)}</td>
            <td>${alarmHtml(bat.alarma_desequilibrio)}</td>
            <td title="${esc(bat.detalle_bms || '')}">${alarmHtml(bat.alarma_bms)}</td>
            <td>${alarmHtml(bat.alarma_comunicacion)}</td>
        `;
        tbody.appendChild(row);
    });
}

// === FUNCIÓN PARA PESTAÑA 2 CON TABLAS ===
function cellAlarmsHtml(batId) {
    const al = batteryCellAlarms[batId];
    if (!al || !al.num_celdas) return '';
    const items = Object.keys(al.celdas).sort((a, b) => a - b).map(cell => {
        const c = al.celdas[cell];
        const det = Object.keys(c).map(k => `${esc(k)}: ${esc(c[k].estado)} (${esc(c[k].valor)})`).join(', ');
        return `<li>Celda ${cell}: ${det}</li>`;
    }).join('');
    return `<div style="color: #c62828; margin-bottom: 8px;"><b>⚠ Celdas en alarma (${al.num_celdas}):</b><ul style="margin: 4px 0;">${items}</ul></div>`;
}

function updateBatteriesDisplay() {
    const container = document.getElementById('batteriesContainer');
    if (!container) return;

    // Verificar si estamos en la pestaña 2
    const tab2 = document.getElementById('tab2');
    if (!tab2 || tab2.style.display !== 'block') return;

    // Número de baterías que esperar (viene con los datos en vivo)
    Promise.resolve({ num_batteries: liveNumBatteries })
        .then(config => {
            const numBatteries = config.num_batteries || 15;
            let html = '';

            // Mostrar cada batería
            for (let i = 1; i <= numBatteries; i++) {
                const batId = i < 10 ? `bat0${i}` : `bat${i}`;
                const data = batteryRawData[batId];

                if (data && Object.keys(data).length > 0) {
                    // Crear tabla para esta batería
                    let tableHtml = `
                        <h3 style="margin-top: 0; color: #333;">🔋 Batería ${i}</h3>
                        ${cellAlarmsHtml(batId)}
                        <table class="data-table battery-detail-table" style="width: 100%; border-collapse: collapse; margin-bottom: 15px;">
                            <thead>
                                <tr>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">Celda</th>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">Voltaje (V)</th>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">Corriente (A)</th>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">Temperatura (°C)</th>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">SOC (%)</th>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">Estado</th>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">Coulomb (Ah)</th>
                                    <th style="border: 1px solid #ddd; padding: 8px; background-color: #f2f2f2;">Balance</th>
                                </tr>
                            </thead>
                            <tbody>
                    `;

                    // Ordenar celdas por número
                    const sortedCells = Object.keys(data).sort((a, b) => parseInt(a) - parseInt(b));

                    sortedCells.forEach(cellNum => {
                        const cell = data[cellNum];
                        if (!cell) return;

                        tableHtml += `
                            <tr style="background-color: ${parseInt(cellNum) % 2 === 0 ? '#f9f9f9' : 'white'};">
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cellNum}</td>
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cell.voltage !== undefined ? parseFloat(cell.voltage).toFixed(3) : '-'}</td>
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cell.corriente !== undefined ? parseFloat(cell.corriente).toFixed(3) : '-'}</td>
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cell.temperatura !== undefined ? parseFloat(cell.temperatura).toFixed(1) : '-'}</td>
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cell.soc !== undefined ? parseFloat(cell.soc).toFixed(1) : '-'}</td>
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cell.estado || '-'}</td>
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cell.coulomb !== undefined ? parseFloat(cell.coulomb).toFixed(3) : '-'}</td>
                                <td style="border: 1px solid #ddd; padding: 8px; text-align: center;">${cell.balance ? 'Sí' : 'No'}</td>
                            </tr>
                        `;
                    });

                    tableHtml += `
                            </tbody>
                        </table>
                    `;

                    html += `<div style="margin-bottom: 30px;">${tableHtml}</div>`;
                } else {
                    const tot = (liveBatteries || {})['battery_' + i];
                    const sinCom = tot && tot.estado === 'Sin comunicación';
                    html += `
                        <div style="margin-bottom: 20px; padding: 15px; border: 1px solid ${sinCom ? '#e57373' : '#eee'}; border-radius: 8px; background: ${sinCom ? '#ffebee' : '#fafafa'};">
                            <h3 style="margin-top: 0; color: ${sinCom ? '#c62828' : '#666'};">🔋 Batería ${i}</h3>
                            <p style="color: ${sinCom ? '#c62828' : '#888'};">${sinCom ? '⚠ Sin comunicación con esta batería' : 'Esperando datos...'}</p>
                        </div>
                    `;
                }
            }

            container.innerHTML = html;
        })
        .catch(error => {
            console.error('Error al cargar configuración:', error);
            container.innerHTML = '<p style="color: red;">❌ Error al cargar la configuración</p>';
        });
}

function updateMqttStatus(status, message) {
    const statusDiv = document.getElementById('mqttStatus');
    if (statusDiv) {
        statusDiv.className = `status-indicator status-${status}`;
        statusDiv.textContent = message;
    }
}

// === DATOS EN VIVO ===
// La web pide los datos a la propia aplicación (GET /api/data) cada pocos
// segundos mientras se ven Totales o Baterías. No usa el broker MQTT.
let liveNumBatteries = 15;
let liveBatteries = null;
let pollTimer = null;
let pollBusy = false;
const POLL_MS = 3000;

function tabVisible(id) {
    const el = document.getElementById(id);
    return !!el && el.style.display === 'block';
}

async function pollData() {
    if (pollBusy || document.hidden) return;
    if (!tabVisible('tab1') && !tabVisible('tab2')) return;
    pollBusy = true;
    try {
        const response = await fetch('/api/data');
        if (!response.ok) throw new Error('HTTP ' + response.status);
        const d = await response.json();
        liveNumBatteries = d.num_batteries || liveNumBatteries;

        updateCiclosStatus(d.ciclos, d.now);
        if (d.system) updateSystemTable(d.system);
        liveBatteries = d.batteries;
        if (d.batteries) updateBatteryTable(d.batteries);
        Object.assign(batteryRawData, d.raw || {});
        Object.keys(batteryCellAlarms).forEach(k => delete batteryCellAlarms[k]);
        Object.assign(batteryCellAlarms, d.cell_alarms || {});
        if (tabVisible('tab2')) updateBatteriesDisplay();

        const age = d.updated ? (d.now - d.updated) : null;
        if (age === null) {
            updateMqttStatus('connecting', '⏳ Esperando la primera lectura de las baterías...');
        } else if (age > 120) {
            updateMqttStatus('disconnected', `⚠️ Sin datos nuevos desde hace ${age} s (revisa el conversor de las baterías)`);
        } else {
            updateMqttStatus('connected', `✅ Datos recibidos (hace ${age} s)`);
        }
    } catch (e) {
        updateMqttStatus('disconnected', '❌ Sin conexión con la aplicación');
    } finally {
        pollBusy = false;
    }
}

function startPolling() {
    if (pollTimer) return;
    pollTimer = setInterval(pollData, POLL_MS);
    pollData();
}

document.addEventListener('DOMContentLoaded', startPolling);
