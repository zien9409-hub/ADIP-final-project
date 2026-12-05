const http = require('node:http');
const fs = require('node:fs/promises');
const path = require('node:path');
const { randomUUID } = require('node:crypto');
const { execFile } = require('node:child_process');
const { Readable } = require('node:stream');
const { promisify } = require('node:util');

const run = promisify(execFile);
const project = path.resolve(__dirname, '..');
const program = path.join(project, 'build', 'adip-finals.exe');
const level3Program = path.join(project, 'build', 'level3-test.exe');
const output = path.join(project, 'output', 'web');
const sample = path.join(project, 'img_final_多焦', '平滑物件', '512');
const fileLimit = 20 * 1024 * 1024;

const defaultLevel3 = {
    beta: 0.80,
    atmosphericLight: 0.92,
    lightX: 0.20,
    lightY: 0.20,
    lightIntensity: 0.15,
    lightSigma: 0.28,
};

const outputs = [
    'result_fused.png',
    'result_foreground_mask.png',
    'result_background_mask.png',
    'result_focus_strength.png',
    'result_soft_depth.png',
    'result_transmission.png',
    'result_level3.png',
    'result_virtual_light.png',
];

const staticFiles = new Map([
    ['/', ['index.html', 'text/html; charset=utf-8']],
    ['/styles.css', ['styles.css', 'text/css; charset=utf-8']],
    ['/app.js', ['app.js', 'text/javascript; charset=utf-8']],
]);

class RequestError extends Error {
    constructor(status, message) {
        super(message);
        this.status = status;
    }
}

function sendJson(response, status, data) {
    response.writeHead(status, {
        'Content-Type': 'application/json; charset=utf-8',
        'Cache-Control': 'no-store',
    });
    response.end(JSON.stringify(data));
}

async function sendFile(response, filename, type) {
    const data = await fs.readFile(filename);
    response.writeHead(200, { 'Content-Type': type, 'Cache-Control': 'no-cache' });
    response.end(data);
}

async function readUploads(request) {
    const type = request.headers['content-type'] || '';
    const length = Number(request.headers['content-length']);
    if (!type.startsWith('multipart/form-data;') || !Number.isSafeInteger(length) || length < 1) {
        throw new RequestError(400, '請從選圖區提交 A 和 B 影像。');
    }
    if (length > 3 * fileLimit + 65536) {
        throw new RequestError(413, '每張影像上限為 20 MB。');
    }

    let form;
    try {
        form = await new Request('http://localhost', {
            method: 'POST',
            headers: { 'Content-Type': type },
            body: Readable.toWeb(request),
            duplex: 'half',
        }).formData();
    } catch {
        throw new RequestError(400, '無法讀取上傳的檔案，請重新選圖。');
    }

    const files = [['A', form.get('A')], ['B', form.get('B')], ['F', form.get('F')]];
    for (const [label, file] of files) {
        if (label === 'F' && file === null) continue;
        if (!file || typeof file.arrayBuffer !== 'function' || file.size === 0) {
            throw new RequestError(400, `請提供有效的 ${label} 影像。`);
        }
        if (file.size > fileLimit) {
            throw new RequestError(413, `${label} 影像超過 20 MB。`);
        }
    }
    return files.filter(([, file]) => file !== null);
}

async function readJson(request) {
    const chunks = [];
    let length = 0;
    for await (const chunk of request) {
        length += chunk.length;
        if (length > 16384) throw new RequestError(413, 'Level 3 參數資料過大。');
        chunks.push(chunk);
    }
    try {
        return JSON.parse(Buffer.concat(chunks).toString('utf8'));
    } catch {
        throw new RequestError(400, '無法讀取 Level 3 參數。');
    }
}

function numeric(value, name, min, max) {
    const number = Number(value);
    if (!Number.isFinite(number) || number < min || number > max) {
        throw new RequestError(400, `${name} 參數超出允許範圍。`);
    }
    return number;
}

function parseLevel3Parameters(data) {
    return {
        beta: numeric(data.beta, 'Fog Density', 0, 3),
        atmosphericLight: numeric(data.atmosphericLight, 'Atmospheric Light', 0, 1),
        lightX: numeric(data.lightX, 'Light X', 0, 1),
        lightY: numeric(data.lightY, 'Light Y', 0, 1),
        lightIntensity: numeric(data.lightIntensity, 'Light Intensity', 0, 1),
        lightSigma: numeric(data.lightSigma, 'Light Spread', 0.01, 2),
    };
}

function explainProcessingError(error, level3 = false) {
    if (error.code === 'ENOENT') {
        return new RequestError(
            500,
            level3
                ? '找不到 Level 3 C++ 執行檔，請先建置 build/level3-test.exe。'
                : '找不到 C++ 執行檔，請先建置 build/adip-finals.exe。'
        );
    }
    if (error.killed) {
        return new RequestError(408, '處理時間過長，請試試尺寸較小的影像。');
    }
    const message = error.stderr || '';
    if (message.includes('A and B must have the same dimensions')) {
        return new RequestError(400, 'A 和 B 的長寬必須相同。');
    }
    if (message.includes('F must have the same dimensions')) {
        return new RequestError(400, '參考圖 F 的長寬必須與 A、B 相同。');
    }
    if (message.includes('Level 3 image size mismatch')) {
        return new RequestError(400, 'Level 3 使用的影像尺寸不一致。');
    }
    const unreadable = message.match(/Cannot decode[^\r\n]*result_([ABF])\.png/i);
    if (unreadable) {
        return new RequestError(400, `無法讀取 ${unreadable[1]} 影像，請確認檔案可以開啟。`);
    }
    console.error(error);
    return new RequestError(500, level3 ? 'Level 3 渲染失敗。' : '影像處理失敗，請確認 C++ 執行檔和 OpenCV 可以正常啟動。');
}

async function runLevel3(folder, params) {
    const args = [
        '--web',
        path.join(folder, 'input_A.png'),
        path.join(folder, 'input_B.png'),
        path.join(folder, 'result_fused.png'),
        path.join(folder, 'result_foreground_mask.png'),
        path.join(folder, 'result_background_mask.png'),
        folder,
        String(params.beta),
        String(params.atmosphericLight),
        String(params.lightX),
        String(params.lightY),
        String(params.lightIntensity),
        String(params.lightSigma),
    ];

    try {
        await run(level3Program, args, {
            cwd: project,
            timeout: 60000,
            windowsHide: true,
        });
    } catch (error) {
        throw explainProcessingError(error, true);
    }
}

function level3Urls(id, version = '') {
    const suffix = version ? `?v=${version}` : '';
    return {
        focusStrength: `/results/${id}/result_focus_strength.png${suffix}`,
        softDepth: `/results/${id}/result_soft_depth.png${suffix}`,
        transmission: `/results/${id}/result_transmission.png${suffix}`,
        level3: `/results/${id}/result_level3.png${suffix}`,
        virtualLight: `/results/${id}/result_virtual_light.png${suffix}`,
    };
}

async function processImages(request) {
    const files = await readUploads(request);
    await fs.mkdir(output, { recursive: true });
    const workspace = await fs.mkdtemp(path.join(output, '.job-'));

    try {
        const inputs = [];
        for (const [label, file] of files) {
            const name = `result_${label}.png`;
            await fs.writeFile(path.join(workspace, name), Buffer.from(await file.arrayBuffer()));
            inputs.push(name);
        }

        let report;
        try {
            ({ stdout: report } = await run(program, inputs, {
                cwd: workspace,
                timeout: 60000,
                windowsHide: true,
            }));
        } catch (error) {
            throw explainProcessingError(error);
        }

        const result = report.match(/^result: ([\d.]+) ms(?:\s+PSNR (inf|[\d.]+) dB\s+MS-SSIM ([\d.]+|n\/a))?/mi);
        if (!result || (files.length === 3 && !result[2])) {
            throw new RequestError(500, '無法讀取 C++ 執行檔產生的評估結果。');
        }

        // Level 3 web mode reads the original A/B plus the Level 1/2 outputs.
        await fs.copyFile(path.join(workspace, 'result_A.png'), path.join(workspace, 'output', 'input_A.png'));
        await fs.copyFile(path.join(workspace, 'result_B.png'), path.join(workspace, 'output', 'input_B.png'));
        await runLevel3(path.join(workspace, 'output'), defaultLevel3);

        const id = randomUUID();
        const finalFolder = path.join(output, id);
        await fs.rename(path.join(workspace, 'output'), finalFolder);

        const [fused, foreground, background] = [
            'result_fused.png',
            'result_foreground_mask.png',
            'result_background_mask.png',
        ].map(name => `/results/${id}/${name}`);

        return {
            jobId: id,
            fused,
            foreground,
            background,
            ...level3Urls(id),
            elapsed: result[1],
            psnr: result[2] === 'inf' ? '∞' : result[2] || null,
            msSsim: result[3] && result[3] !== 'n/a' ? result[3] : null,
        };
    } finally {
        await fs.rm(workspace, { recursive: true, force: true }).catch(error => console.error(error));
    }
}

async function rerenderLevel3(request) {
    const data = await readJson(request);
    const id = String(data.jobId || '');
    if (!/^[a-f0-9-]{36}$/i.test(id)) {
        throw new RequestError(400, '找不到本次影像處理工作。');
    }

    const folder = path.join(output, id);
    try {
        const stat = await fs.stat(folder);
        if (!stat.isDirectory()) throw new Error('not-directory');
    } catch {
        throw new RequestError(404, '本次影像處理結果已不存在，請重新處理 A、B。');
    }

    const params = parseLevel3Parameters(data);
    await runLevel3(folder, params);
    return level3Urls(id, Date.now());
}

const server = http.createServer(async (request, response) => {
    try {
        const host = request.headers.host || '';
        if (!/^(?:127\.0\.0\.1|localhost):\d+$/.test(host) ||
            (request.headers.origin && request.headers.origin !== `http://${host}`)) {
            throw new RequestError(403, '請透過本機網址開啟此頁面。');
        }

        const pathname = new URL(request.url, 'http://localhost').pathname;

        if (request.method === 'POST' && pathname === '/api/process') {
            sendJson(response, 200, await processImages(request));
            return;
        }

        if (request.method === 'POST' && pathname === '/api/level3') {
            sendJson(response, 200, await rerenderLevel3(request));
            return;
        }

        if (request.method === 'GET') {
            if (pathname === '/api/health') {
                response.writeHead(204, { 'X-ADIP-Web': 'fusion', 'Cache-Control': 'no-store' });
                response.end();
                return;
            }

            if (staticFiles.has(pathname)) {
                const [name, type] = staticFiles.get(pathname);
                await sendFile(response, path.join(__dirname, name), type);
                return;
            }

            const example = pathname.match(/^\/sample\/([ABF])\.png$/);
            if (example) {
                await sendFile(response, path.join(sample, `512_${example[1]}.png`), 'image/png');
                return;
            }

            const result = pathname.match(/^\/results\/([a-f0-9-]{36})\/([^/]+)$/);
            if (result && outputs.includes(result[2])) {
                await sendFile(response, path.join(output, result[1], result[2]), 'image/png');
                return;
            }
        }

        throw new RequestError(404, '找不到指定的檔案。');
    } catch (error) {
        if (error instanceof RequestError) {
            sendJson(response, error.status, { error: error.message });
        } else if (error.code === 'ENOENT') {
            sendJson(response, 404, { error: '找不到指定的檔案。' });
        } else {
            console.error(error);
            sendJson(response, 500, { error: '本機服務遇到錯誤。' });
        }
    }
});

const launcherPort = process.argv[2] === '--port' ? process.argv[3] : undefined;
server.listen(Number(launcherPort ?? process.env.PORT ?? 8080), '127.0.0.1', () => {
    console.log(`ADIP 多焦影像融合 + Level 3 · http://127.0.0.1:${server.address().port}`);
});
