const find = selector => document.querySelector(selector);
const cards = [...document.querySelectorAll('[data-input]')];
const modes = [...document.querySelectorAll('[data-mode]')];
const panes = [...document.querySelectorAll('.image-pane')];
const selected = {};
const comparison = find('#comparison');
const processButton = find('#process');
const sampleButton = find('#sample');
const download = find('#download');
const downloadLevel3 = find('#download-level3');
const zoomOut = find('#zoom-out');
const zoomIn = find('#zoom-in');
const zoomReset = find('#zoom-reset');
const level3Controls = find('#level3-controls');
const level3Status = find('#level3-status');
const sliders = [...document.querySelectorAll('#level3-controls input[type="range"]')];
let result;
let mode = 'compare';
let busy = false;
let level3Busy = false;
let zoom = 1;
let panX = 0;
let panY = 0;
let drag;

function setStatus(message, error = false) {
    const status = find('#status');
    status.textContent = message;
    status.classList.toggle('error', error);
}

function updateInputControls() {
    const locked = busy || level3Busy;
    processButton.disabled = locked || !selected.A || !selected.B;
    sampleButton.disabled = locked;
    for (const card of cards) {
        card.querySelector('.dropzone').disabled = locked;
        card.querySelector('.clear').disabled = locked;
    }
    for (const slider of sliders) slider.disabled = locked || !result;
}

function setFile(card, file) {
    const label = card.dataset.input;
    if (selected[label]) {
        URL.revokeObjectURL(selected[label].url);
        delete selected[label];
    }
    const preview = card.querySelector('img');
    const filename = card.querySelector('.filename');
    if (file) {
        const url = URL.createObjectURL(file);
        selected[label] = { file, url };
        preview.src = url;
        filename.textContent = file.name;
        filename.title = file.name;
    } else {
        preview.removeAttribute('src');
    }
    preview.hidden = filename.hidden = card.querySelector('.clear').hidden = !file;
    card.querySelector('.pick-placeholder').hidden = Boolean(file);
}

function changeFile(card, file) {
    if (busy || level3Busy) return;
    if (file && file.size > 20 * 1024 * 1024) {
        setStatus('每張影像上限為 20 MB，請改選較小的檔案。', true);
        return;
    }
    setFile(card, file);
    result = undefined;
    mode = 'compare';
    setZoom(1);
    updateInputControls();
    showResults();
    setStatus(selected.A && selected.B ? '已選擇 A、B，可以開始處理。' : '請選擇 A、B 兩張相同尺寸的影像。');
}

function applyZoom() {
    const limit = (zoom - 1) / 2;
    panX = Math.max(-limit, Math.min(limit, panX));
    panY = Math.max(-limit, Math.min(limit, panY));
    comparison.style.setProperty('--scale', zoom);
    comparison.style.setProperty('--pan-x', `${100 * panX}%`);
    comparison.style.setProperty('--pan-y', `${100 * panY}%`);
    comparison.classList.toggle('zoomed', zoom > 1);
    find('#zoom-hint').hidden = zoom === 1;
    zoomReset.textContent = `${zoom * 100}%`;
    zoomOut.disabled = !result || zoom === 1;
    zoomIn.disabled = !result || zoom === 4;
    zoomReset.disabled = !result || zoom === 1;
}

function setZoom(value) {
    zoom = Math.max(1, Math.min(4, value));
    applyZoom();
}

function showResults() {
    const views = {
        compare: [
            ['合成圖', result?.fused, '處理完成後顯示'],
            ['參考圖 F', selected.F?.url, '選擇 F 後可對照'],
        ],
        originals: [['短焦 A', selected.A?.url], ['長焦 B', selected.B?.url]],
        masks: [['前景遮罩', result?.foreground], ['背景遮罩', result?.background]],
        level3: [['大氣散射結果', result?.level3], ['虛擬光源結果', result?.virtualLight]],
        depth: [['Soft Depth Map', result?.softDepth], ['Transmission Map', result?.transmission]],
    };

    views[mode].forEach(([label, url, empty], index) => {
        const pane = panes[index];
        pane.querySelector('figcaption').textContent = label;
        const image = pane.querySelector('img');
        const placeholder = pane.querySelector('.placeholder');
        image.alt = label;
        if (url) image.src = url;
        else image.removeAttribute('src');
        image.hidden = !url;
        placeholder.hidden = Boolean(url);
        placeholder.textContent = empty || '';
    });

    for (const button of modes) {
        button.disabled = !result;
        button.setAttribute('aria-pressed', String(button.dataset.mode === mode));
    }

    download.hidden = !result;
    downloadLevel3.hidden = !result?.level3;
    if (result) download.href = result.fused;
    if (result?.level3) downloadLevel3.href = result.level3;

    find('#psnr').textContent = result?.psnr ?? '—';
    find('#ms-ssim').textContent = result?.msSsim ?? '—';
    const note = find('#metric-note');
    note.hidden = Boolean(result?.msSsim);
    note.textContent = !result ? '提供 F 後顯示評估分數。'
        : !selected.F ? '本次未提供 F。'
        : '計算 MS-SSIM 需要至少 161 × 161 像素。';

    level3Controls.hidden = !result;
    applyZoom();
}

function updateSliderLabels() {
    find('#beta-value').textContent = Number(find('#beta').value).toFixed(2);
    find('#atmospheric-value').textContent = Number(find('#atmospheric-light').value).toFixed(2);
    find('#light-x-value').textContent = Number(find('#light-x').value).toFixed(2);
    find('#light-y-value').textContent = Number(find('#light-y').value).toFixed(2);
    find('#light-intensity-value').textContent = Number(find('#light-intensity').value).toFixed(2);
    find('#light-sigma-value').textContent = Number(find('#light-sigma').value).toFixed(2);
}

function level3Parameters() {
    return {
        jobId: result.jobId,
        beta: Number(find('#beta').value),
        atmosphericLight: Number(find('#atmospheric-light').value),
        lightX: Number(find('#light-x').value),
        lightY: Number(find('#light-y').value),
        lightIntensity: Number(find('#light-intensity').value),
        lightSigma: Number(find('#light-sigma').value),
    };
}

async function rerenderLevel3() {
    if (!result?.jobId || level3Busy || busy) return;
    level3Busy = true;
    level3Status.textContent = '重新渲染中…';
    updateInputControls();
    try {
        const response = await fetch('/api/level3', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify(level3Parameters()),
        });
        const data = await response.json();
        if (!response.ok) throw new Error(data.error || 'Level 3 渲染失敗。');
        Object.assign(result, data);
        showResults();
        level3Status.textContent = '已更新';
        if (mode === 'level3' || mode === 'depth') {
            find('#results').scrollIntoView({ block: 'nearest' });
        }
    } catch (error) {
        level3Status.textContent = '更新失敗';
        setStatus(error.message === 'Failed to fetch' ? '無法連線到本機影像服務。' : error.message, true);
    } finally {
        level3Busy = false;
        updateInputControls();
    }
}

for (const card of cards) {
    const input = card.querySelector('input');
    const zone = card.querySelector('.dropzone');
    zone.addEventListener('click', () => input.click());
    input.addEventListener('change', () => {
        if (input.files[0]) changeFile(card, input.files[0]);
        input.value = '';
    });
    card.querySelector('.clear').addEventListener('click', () => changeFile(card));
    zone.addEventListener('dragover', event => {
        event.preventDefault();
        if (!busy && !level3Busy) zone.classList.add('dragging');
    });
    zone.addEventListener('dragleave', () => zone.classList.remove('dragging'));
    zone.addEventListener('drop', event => {
        event.preventDefault();
        zone.classList.remove('dragging');
        if (event.dataTransfer.files[0]) changeFile(card, event.dataTransfer.files[0]);
    });
}

sampleButton.addEventListener('click', async () => {
    busy = true;
    updateInputControls();
    setStatus('正在載入 512 安全帽範例…');
    try {
        const examples = await Promise.all(cards.map(async card => {
            const label = card.dataset.input;
            const response = await fetch(`/sample/${label}.png`);
            if (!response.ok) throw new Error('找不到 512 安全帽範例。');
            const blob = await response.blob();
            return new File([blob], `512_${label}.png`, { type: blob.type });
        }));
        result = undefined;
        mode = 'compare';
        cards.forEach((card, index) => setFile(card, examples[index]));
        setZoom(1);
        showResults();
        setStatus('已載入 512 安全帽範例，可以開始處理。');
    } catch (error) {
        setStatus(error.message, true);
    } finally {
        busy = false;
        updateInputControls();
    }
});

find('#upload-form').addEventListener('submit', async event => {
    event.preventDefault();
    if (busy || level3Busy || !selected.A || !selected.B) return;
    busy = true;
    updateInputControls();
    processButton.textContent = '處理中…';
    setStatus('正在融合 A、B 並建立 Level 3 大氣渲染…');
    try {
        const form = new FormData();
        for (const [name, { file }] of Object.entries(selected)) form.set(name, file);
        const response = await fetch('/api/process', { method: 'POST', body: form });
        const data = await response.json();
        if (!response.ok) throw new Error(data.error || '影像處理失敗。');
        result = data;
        mode = 'compare';
        setZoom(1);
        showResults();
        level3Status.textContent = '預設參數';
        setStatus(`處理完成（Level 1/2：${result.elapsed} ms）。`);
        find('#results').scrollIntoView({ block: 'start' });
    } catch (error) {
        setStatus(error.message === 'Failed to fetch' ? '無法連線到本機影像服務。' : error.message, true);
    } finally {
        busy = false;
        processButton.textContent = '開始處理';
        updateInputControls();
    }
});

for (const button of modes) {
    button.addEventListener('click', () => {
        mode = button.dataset.mode;
        showResults();
    });
}

for (const slider of sliders) {
    slider.addEventListener('input', updateSliderLabels);
    slider.addEventListener('change', rerenderLevel3);
}

zoomOut.addEventListener('click', () => setZoom(zoom - 0.25));
zoomIn.addEventListener('click', () => setZoom(zoom + 0.25));
zoomReset.addEventListener('click', () => setZoom(1));

for (const pane of panes) {
    const viewport = pane.querySelector('.viewport');
    viewport.addEventListener('pointerdown', event => {
        if (zoom === 1 || pane.querySelector('img').hidden || event.button !== 0) return;
        viewport.setPointerCapture(event.pointerId);
        drag = { pointer: event.pointerId, x: event.clientX, y: event.clientY, panX, panY };
    });
    viewport.addEventListener('pointermove', event => {
        if (drag?.pointer !== event.pointerId) return;
        panX = drag.panX + (event.clientX - drag.x) / viewport.clientWidth;
        panY = drag.panY + (event.clientY - drag.y) / viewport.clientHeight;
        applyZoom();
    });
    viewport.addEventListener('lostpointercapture', () => { drag = undefined; });
}

updateSliderLabels();
