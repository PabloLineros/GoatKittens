/*
 * EXPLODING KITTENS - WebSocket Proxy
 * Puente entre el browser (WebSocket) y el servidor C (TCP)
 *
 * Instalar: npm install ws
 * Ejecutar: node proxy.js
 */

const WebSocket = require('ws');
const net = require('net');

const WS_PORT = 3001;       // Puerto WebSocket (browser se conecta acá)
const TCP_HOST = '127.0.0.1';
const TCP_PORT = 8080;      // Puerto del servidor C

const wss = new WebSocket.Server({ port: WS_PORT });
console.log(`[PROXY] WebSocket escuchando en ws://localhost:${WS_PORT}`);

wss.on('connection', (ws) => {
    console.log('[PROXY] Browser conectado');

    // Crear conexión TCP al servidor C
    const tcp = new net.Socket();
    let buffer = '';

    tcp.connect(TCP_PORT, TCP_HOST, () => {
        console.log('[PROXY] Conectado al servidor C');
    });

    // TCP → WebSocket (servidor C → browser)
    tcp.on('data', (data) => {
        buffer += data.toString();
        const lines = buffer.split('\n');
        buffer = lines.pop(); // guardar fragmento incompleto
        lines.forEach(line => {
            if (line.trim()) {
                console.log(`[PROXY] C→Browser: ${line}`);
                if (ws.readyState === WebSocket.OPEN) {
                    ws.send(line);
                }
            }
        });
    });

    // WebSocket → TCP (browser → servidor C)
    ws.on('message', (msg) => {
        const str = msg.toString();
        console.log(`[PROXY] Browser→C: ${str}`);
        tcp.write(str + '\n');
    });

    tcp.on('close', () => {
        console.log('[PROXY] Servidor C cerró conexión');
        ws.close();
    });

    tcp.on('error', (err) => {
        console.error('[PROXY] Error TCP:', err.message);
        ws.send(`ERROR||server_unreachable`);
        ws.close();
    });

    ws.on('close', () => {
        console.log('[PROXY] Browser desconectado');
        tcp.destroy();
    });

    ws.on('error', (err) => {
        console.error('[PROXY] Error WS:', err.message);
        tcp.destroy();
    });
});
