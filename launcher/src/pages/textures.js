import { getCurrentWebview } from '@tauri-apps/api/webview';
import { api, esc, icon, refreshIcons, errText, toast } from '../util.js';
import { t } from '../i18n.js';

function formatBytes(bytes) {
  if (!bytes || bytes <= 0) return '0 B';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  if (bytes < 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
  return `${(bytes / (1024 * 1024 * 1024)).toFixed(2)} GB`;
}

export async function render(el, ctx) {
  let snapshot = null;
  let draftOrder = [];
  let draftDisabled = new Set();
  let importNotices = null; // { name, warnings }
  let logModal = null; // { file, lines, total_matched }
  const expanded = new Set();
  let dragSource = null;

  function syncDraft(snap) {
    snapshot = snap;
    draftOrder = snap.packs.map((p) => p.folder);
    draftDisabled = new Set(snap.packs.filter((p) => !p.enabled).map((p) => p.folder));
  }

  function dirtyCount() {
    if (!snapshot) return 0;
    let count = 0;
    const origOrder = snapshot.packs.map((p) => p.folder);
    if (origOrder.length !== draftOrder.length || origOrder.some((v, i) => v !== draftOrder[i])) count++;
    for (const p of snapshot.packs) {
      const origEnabled = p.enabled;
      const nowEnabled = !draftDisabled.has(p.folder);
      if (origEnabled !== nowEnabled) count++;
    }
    return count;
  }

  function hasDrawer(p) {
    return Boolean(
      p.meta_error ||
      p.meta?.description ||
      p.conflicts.length ||
      (p.runtime_status?.error_samples?.length ?? 0) > 0,
    );
  }

  function chipHtml(cls, label, titleAttr = '') {
    const tAttr = titleAttr ? ` title="${esc(titleAttr)}"` : '';
    return `<span class="mod-chip ${cls}"${tAttr}>${esc(label)}</span>`;
  }

  function healthLabel(p, enabled) {
    if (!enabled || p.health === 'off') {
      return { light: 'off', text: t('textures.healthDisabled'), tip: t('textures.healthDisabledTip') };
    }
    const rt = p.runtime_status || {};
    if (p.health === 'green') {
      return {
        light: 'green',
        text: t('textures.healthActive', { hits: rt.hits || 0 }),
        tip: t('textures.healthActiveTip', { hits: rt.hits || 0, total: p.unique_hashes }),
      };
    }
    if (p.health === 'red') {
      if (p.health_reason === 'empty') {
        return { light: 'red', text: t('textures.healthEmpty'), tip: t('textures.healthEmptyTip') };
      }
      return {
        light: 'red',
        text: t('textures.healthError', { count: rt.errors || 0 }),
        tip: (rt.error_samples?.[0]) || t('textures.healthErrorTip'),
      };
    }
    if (p.health_reason === 'partial') {
      return {
        light: 'yellow',
        text: t('textures.healthPartial', { hits: rt.hits || 0, errors: rt.errors || 0 }),
        tip: t('textures.healthPartialTip'),
      };
    }
    if (p.health_reason === 'indexed') {
      return {
        light: 'yellow',
        text: t('textures.healthIndexed', { count: rt.indexed_files || p.unique_hashes }),
        tip: t('textures.healthIndexedTip'),
      };
    }
    return { light: 'yellow', text: t('textures.healthNotVerified'), tip: t('textures.healthNotVerifiedTip') };
  }

  function renderConflicts(p) {
    if (!p.conflicts.length) return '';
    return `<div>
      <div class="mod-subhead">${esc(t('textures.conflictsHeader', { count: p.conflict_count }))}</div>
      <ul class="mod-conflicts">
        ${p.conflicts
          .map((c) => {
            const msg = c.role === 'wins'
              ? t('textures.conflictWins', { peer: c.peer })
              : t('textures.conflictLoses', { peer: c.peer });
            return `<li><code>${esc(c.file || c.hash)}</code> — ${esc(msg)}</li>`;
          })
          .join('')}
        ${p.conflict_count > p.conflicts.length ? `<li class="dim">… +${p.conflict_count - p.conflicts.length}</li>` : ''}
      </ul>
    </div>`;
  }

  function renderRuntimeErrors(p) {
    const errs = p.runtime_status?.error_samples || [];
    if (!errs.length) return '';
    return `<div>
      <div class="mod-subhead">${esc(t('textures.runtimeErrorsHeader', { count: p.runtime_status.errors }))}</div>
      <ul class="mod-conflicts">
        ${errs.map((line) => `<li><code>${esc(line)}</code></li>`).join('')}
      </ul>
    </div>`;
  }

  function renderPackCard(p, idx, total) {
    const enabled = !draftDisabled.has(p.folder);
    const isOpen = expanded.has(p.folder);
    const drawerAvail = hasDrawer(p);
    const hl = healthLabel(p, enabled);
    const cardState = !enabled
      ? 'disabled'
      : hl.light === 'red'
        ? 'danger'
        : hl.light === 'yellow' && p.health_reason === 'partial'
          ? 'warn'
          : (idx === 0 ? 'accent' : '');

    const title = p.meta?.name ? p.meta.name : p.folder;
    const subParts = [];
    if (p.meta?.name && p.meta.name !== p.folder) subParts.push(p.folder);
    if (p.meta?.version) subParts.push(`v${p.meta.version}`);
    if (p.meta?.author) subParts.push(p.meta.author);

    const badges = [];
    if (enabled) {
      const hlCls = hl.light === 'green' ? 'ok' : hl.light === 'red' ? 'danger' : 'warn';
      badges.push(chipHtml(hlCls, hl.text, hl.tip));
    }
    if (p.dds_count > 0) badges.push(chipHtml('cat', `DDS · ${p.dds_count}`));
    if (p.png_count > 0) badges.push(chipHtml('cat', `PNG · ${p.png_count}`));
    if (p.total_bytes > 0) badges.push(chipHtml('', formatBytes(p.total_bytes)));
    if (p.meta?.map_res) badges.push(chipHtml('', p.meta.map_res));
    if (p.conflict_count > 0 && enabled) {
      const hoverSummary = p.conflicts
        .slice(0, 8)
        .map((c) => `${c.file || c.hash}: ${c.role === 'wins' ? t('textures.conflictWins', { peer: c.peer }) : t('textures.conflictLoses', { peer: c.peer })}`)
        .join('\n');
      badges.push(chipHtml('warn', t('textures.capConflicts', { count: p.conflict_count }), hoverSummary));
    }

    let drawerHtml = '';
    if (isOpen && drawerAvail) {
      drawerHtml = `<div class="mod-drawer">
        ${p.meta_error ? `<div class="banner warn">${icon('triangle-alert')}<div>${esc(p.meta_error)}</div></div>` : ''}
        ${p.meta?.description ? `<p class="dim">${esc(p.meta.description)}</p>` : ''}
        ${renderRuntimeErrors(p)}
        ${renderConflicts(p)}
      </div>`;
    }

    const rankLabel = idx === 0 ? t('mods.rankTop') : `#${idx + 1}`;

    return `<div class="mod-card ${cardState}" data-folder="${esc(p.folder)}" draggable="true">
      <div class="mod-head">
        <span class="mod-grip" title="${esc(t('mods.dragHint'))}">${icon('grip-vertical')}</span>
        <span class="mod-light ${hl.light}" title="${esc(hl.tip)}"></span>
        <input type="checkbox" data-toggle-pack="${esc(p.folder)}" ${enabled ? 'checked' : ''} aria-label="${esc(title)}" />
        <div class="mod-title-wrap">
          <span class="mod-name">${esc(title)}</span>
          ${subParts.length ? `<span class="mod-meta">${esc(subParts.join(' · '))}</span>` : ''}
        </div>
        <span class="mod-rank">${esc(rankLabel)}</span>
        <div class="mod-actions">
          <button class="btn icon-sm" data-move="${esc(p.folder)}" data-dir="-1" ${idx === 0 ? 'disabled' : ''} title="${esc(t('mods.moveUp'))}">${icon('chevron-up')}</button>
          <button class="btn icon-sm" data-move="${esc(p.folder)}" data-dir="1" ${idx === total - 1 ? 'disabled' : ''} title="${esc(t('mods.moveDown'))}">${icon('chevron-down')}</button>
          <button class="btn icon-sm" data-open-pack="${esc(p.folder)}" title="${esc(t('textures.openOneFolder'))}">${icon('folder-open')}</button>
          <button class="btn icon-sm danger-icon" data-delete-pack="${esc(p.folder)}" ${snapshot.game_running ? 'disabled' : ''} title="${esc(t('textures.deletePack'))}">${icon('trash-2')}</button>
          ${drawerAvail ? `<button class="btn icon-sm" data-expand="${esc(p.folder)}" title="${esc(t('mods.toggleDetails'))}">${icon(isOpen ? 'chevron-down' : 'chevron-right')}</button>` : ''}
        </div>
      </div>
      ${badges.length ? `<div class="mod-badges">${badges.join('')}</div>` : ''}
      ${drawerHtml}
    </div>`;
  }

  function renderLogModal() {
    if (!logModal) return '';
    return `<div class="modal-backdrop" id="tex-log-backdrop">
      <div class="modal-card" style="padding: var(--space-4)">
        <div class="row between">
          <strong>${esc(t('textures.logTitle'))}</strong>
          <button class="btn icon-sm" id="close-tex-log">${icon('x')}</button>
        </div>
        <div class="row between wrap">
          <span class="faint" style="font-size: var(--font-size-xs)">${esc(logModal.file)}</span>
          <span class="chip">${esc(t('textures.logCount', { count: logModal.total_matched }))}</span>
        </div>
        ${logModal.lines.length
          ? `<pre class="mod-log-pre">${esc(logModal.lines.join('\n'))}</pre>`
          : `<p class="dim">${esc(t('textures.logEmpty'))}</p>`}
      </div>
    </div>`;
  }

  function draw() {
    if (!snapshot) {
      el.innerHTML = `<div class="page"><div class="hero"><h1>${esc(t('textures.title'))}</h1><p class="dim lead">${esc(t('textures.loading'))}</p></div></div>`;
      return;
    }

    const packByFolder = new Map(snapshot.packs.map((p) => [p.folder, p]));
    const orderedPacks = draftOrder.map((f) => packByFolder.get(f)).filter(Boolean);
    const enabledCount = orderedPacks.filter((p) => !draftDisabled.has(p.folder)).length;
    const disabledCount = orderedPacks.length - enabledCount;
    const dirty = dirtyCount();

    const summary = orderedPacks.length
      ? t('textures.summaryChip', { enabled: enabledCount, disabled: disabledCount })
      : t('textures.emptyChip');

    el.innerHTML = `
      <div class="page">
        <div class="mods-header">
          <div>
            <h1>${esc(t('textures.title'))}</h1>
            <p class="mods-subtitle">${esc(t('textures.priorityNote'))}</p>
          </div>
          <div class="mods-pills">
            <span class="chip ${enabledCount ? 'ok' : ''}">${icon('layers')}<span>${esc(summary)}</span></span>
            ${snapshot.total_unique_hashes > 0
              ? `<span class="chip">${esc(t('textures.hashSummaryChip', { count: snapshot.total_unique_hashes }))}</span>`
              : ''}
            ${snapshot.total_conflicts > 0
              ? `<span class="chip warn">${icon('triangle-alert')}<span>${esc(t('textures.conflictSummaryChip', { count: snapshot.total_conflicts }))}</span></span>`
              : ''}
          </div>
        </div>

        <div class="mods-toolbar">
          <div class="mods-toolbar-group">
            <button class="btn sm" id="import-tex-file" title="${esc(t('textures.pickFileTitle'))}">${icon('upload')}${esc(t('textures.importFile'))}</button>
            <button class="btn sm" id="add-tex-folder">${icon('plus')}${esc(t('textures.addFolder'))}</button>
            <button class="btn sm" id="view-tex-log">${icon('scroll-text')}${esc(t('textures.viewLog'))}</button>
            <button class="btn sm" id="open-tex-root">${icon('folder-open')}${esc(t('textures.openDirShort'))}</button>
            <button class="btn sm icon-sm" id="refresh-tex" title="${esc(t('mods.refresh'))}">${icon('refresh-cw')}</button>
          </div>
        </div>

        ${importNotices?.warnings?.length ? `<div class="banner warn">
          ${icon('triangle-alert')}
          <div style="flex:1">
            <strong>${esc(t('mods.importWarningsTitle', { name: importNotices.name }))}</strong>
            <ul class="mod-conflicts" style="margin-top: 6px">
              ${importNotices.warnings.map((w) => `<li>${esc(w)}</li>`).join('')}
            </ul>
          </div>
          <button class="btn icon-sm" id="dismiss-tex-notices">${icon('x')}</button>
        </div>` : ''}

        ${snapshot.game_running ? `<div class="banner info">${icon('circle-alert')}<div>${esc(t('textures.runningBanner'))}</div></div>` : ''}
        ${snapshot.root_loose_count > 0 ? `<div class="banner info">${icon('info')}<div>${esc(t('textures.rootLooseBanner', { count: snapshot.root_loose_count }))}</div></div>` : ''}

        ${orderedPacks.length === 0
          ? `<div class="mod-dropzone" id="tex-dropzone">
              ${icon('upload')}
              <div>${esc(t('textures.dropHint'))}</div>
              <div class="mod-drop-path">${esc(snapshot.tex_dir)}</div>
            </div>`
          : `<div class="mod-list">${orderedPacks.map((p, i) => renderPackCard(p, i, orderedPacks.length)).join('')}</div>
             <div class="mod-dropzone compact" id="tex-dropzone">
               ${icon('upload')}<span>${esc(t('textures.dropHintCompact'))}</span>
             </div>`}

        ${dirty > 0 ? `<div class="savebar">
          <span class="dim">${esc(dirty === 1 ? t('common.unsavedOne') : t('common.unsavedMany', { count: dirty }))}</span>
          <div class="row">
            <button class="btn quiet" id="discard-tex">${icon('undo-2')}${esc(t('common.revert'))}</button>
            <button class="btn primary" id="save-tex">${icon('save')}${esc(t('common.save'))}</button>
          </div>
        </div>` : ''}

        ${renderLogModal()}
      </div>`;
    refreshIcons();
    wireEvents();
  }

  async function runImport(sourcePath) {
    try {
      const res = await api('import_tex_pack', { sourcePath });
      syncDraft(res.snapshot);
      importNotices = res.warnings?.length ? { name: res.folder, warnings: res.warnings } : null;
      draw();
      toast(t('textures.added', { name: res.folder, count: res.dds_count + res.png_count }), 'ok');
    } catch (e) {
      toast(errText(e), 'error');
    }
  }

  function movePack(folder, delta) {
    const i = draftOrder.indexOf(folder);
    const j = i + delta;
    if (i < 0 || j < 0 || j >= draftOrder.length) return;
    [draftOrder[i], draftOrder[j]] = [draftOrder[j], draftOrder[i]];
    draw();
  }

  function wireEvents() {
    el.querySelector('#refresh-tex')?.addEventListener('click', load);
    el.querySelector('#open-tex-root')?.addEventListener('click', () => api('open_tex_packs_dir').catch((e) => toast(errText(e), 'error')));
    el.querySelector('#dismiss-tex-notices')?.addEventListener('click', () => {
      importNotices = null;
      draw();
    });

    el.querySelector('#import-tex-file')?.addEventListener('click', async () => {
      const file = await api('pick_tex_pack_file', { title: t('textures.pickFileTitle') }).catch(() => null);
      if (!file) return;
      await runImport(file);
    });

    el.querySelector('#add-tex-folder')?.addEventListener('click', async () => {
      const folder = await api('pick_folder', { title: t('textures.pickFolderTitle'), start: null }).catch(() => null);
      if (!folder) return;
      await runImport(folder);
    });

    el.querySelector('#view-tex-log')?.addEventListener('click', async () => {
      try {
        logModal = await api('read_tex_pack_log');
        draw();
      } catch (e) {
        toast(errText(e), 'error');
      }
    });

    el.querySelector('#close-tex-log')?.addEventListener('click', () => {
      logModal = null;
      draw();
    });
    el.querySelector('#tex-log-backdrop')?.addEventListener('click', (ev) => {
      if (ev.target.id === 'tex-log-backdrop') {
        logModal = null;
        draw();
      }
    });

    el.querySelectorAll('[data-toggle-pack]').forEach((cb) =>
      cb.addEventListener('change', () => {
        const f = cb.dataset.togglePack;
        if (cb.checked) draftDisabled.delete(f);
        else draftDisabled.add(f);
        draw();
      }),
    );

    el.querySelectorAll('[data-move]').forEach((btn) =>
      btn.addEventListener('click', () => movePack(btn.dataset.move, Number(btn.dataset.dir))),
    );

    el.querySelectorAll('[data-open-pack]').forEach((btn) =>
      btn.addEventListener('click', () => api('open_tex_pack_folder', { name: btn.dataset.openPack }).catch((e) => toast(errText(e), 'error'))),
    );

    el.querySelectorAll('[data-delete-pack]').forEach((btn) =>
      btn.addEventListener('click', async () => {
        const name = btn.dataset.deletePack;
        if (!window.confirm(t('textures.deleteConfirm', { name }))) return;
        try {
          const res = await api('delete_tex_pack', { name });
          expanded.delete(name);
          syncDraft(res.snapshot);
          draw();
          toast(t('textures.deleted', { name }), 'ok');
        } catch (e) {
          toast(errText(e), 'error');
        }
      }),
    );

    el.querySelectorAll('[data-expand]').forEach((btn) =>
      btn.addEventListener('click', () => {
        const f = btn.dataset.expand;
        if (expanded.has(f)) expanded.delete(f);
        else expanded.add(f);
        draw();
      }),
    );

    el.querySelector('#discard-tex')?.addEventListener('click', () => {
      syncDraft(snapshot);
      draw();
    });

    el.querySelector('#save-tex')?.addEventListener('click', async () => {
      try {
        const snap = await api('save_tex_packs_state', {
          input: {
            order: draftOrder,
            disabled: Array.from(draftDisabled),
          },
        });
        syncDraft(snap);
        draw();
        toast(t('textures.saved'), 'ok');
      } catch (e) {
        toast(errText(e), 'error');
      }
    });

    el.querySelectorAll('.mod-card').forEach((card) => {
      card.addEventListener('dragstart', (ev) => {
        dragSource = card.dataset.folder;
        ev.dataTransfer.effectAllowed = 'move';
        ev.dataTransfer.setData('text/plain', dragSource);
      });
      card.addEventListener('dragover', (ev) => {
        if (!dragSource || dragSource === card.dataset.folder) return;
        ev.preventDefault();
        const rect = card.getBoundingClientRect();
        const before = ev.clientY < rect.top + rect.height / 2;
        card.classList.toggle('drop-before', before);
        card.classList.toggle('drop-after', !before);
      });
      card.addEventListener('dragleave', () => {
        card.classList.remove('drop-before', 'drop-after');
      });
      card.addEventListener('drop', (ev) => {
        ev.preventDefault();
        const target = card.dataset.folder;
        const before = card.classList.contains('drop-before');
        card.classList.remove('drop-before', 'drop-after');
        if (!dragSource || dragSource === target) return;
        const from = draftOrder.indexOf(dragSource);
        if (from < 0) return;
        draftOrder.splice(from, 1);
        let to = draftOrder.indexOf(target);
        if (!before) to++;
        draftOrder.splice(to, 0, dragSource);
        dragSource = null;
        draw();
      });
      card.addEventListener('dragend', () => {
        dragSource = null;
        el.querySelectorAll('.mod-card').forEach((c) => c.classList.remove('drop-before', 'drop-after'));
      });
    });
  }

  // Subscribe to Tauri 2 native OS file drag-and-drop for .zip / .7z / folder texture packs.
  try {
    const unlisten = await getCurrentWebview().onDragDropEvent(async (event) => {
      if (!el.isConnected) {
        unlisten();
        return;
      }
      if (dragSource) return;
      const dz = el.querySelector('#tex-dropzone');
      const kind = event.payload?.type;
      if (kind === 'over' || kind === 'enter') {
        dz?.classList.add('active');
      } else if (kind === 'leave' || kind === 'cancel') {
        dz?.classList.remove('active');
      } else if (kind === 'drop') {
        dz?.classList.remove('active');
        const paths = event.payload?.paths ?? [];
        for (const p of paths) {
          await runImport(p);
        }
      }
    });
  } catch {
    // Plain browser preview without Tauri runtime: ignore.
  }

  async function load() {
    try {
      const snap = await api('list_tex_packs');
      syncDraft(snap);
      draw();
    } catch (e) {
      el.innerHTML = `<div class="page"><div class="banner danger">${icon('circle-x')}<div>${esc(errText(e))}</div></div></div>`;
      refreshIcons();
    }
  }

  ctx.onStatus?.((s) => {
    if (snapshot) {
      snapshot.game_running = s.state === 'running';
      draw();
    }
  });

  draw();
  await load();
}
