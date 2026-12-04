import * as THREE from 'three';
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
import { FBXLoader } from 'three/examples/jsm/loaders/FBXLoader.js';
import * as SkeletonUtils from 'three/examples/jsm/utils/SkeletonUtils.js';

// Fallback 1x1 white PNG data URI for missing external textures so meshes never turn solid black
const FALLBACK_TEXTURE_URI =
  'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+ip1sAAAAASUVORK5CYII=';

const BG_PRESETS = {
  dark: 0x11131a,
  slate: 0x262c3a,
  light: 0xdce1ea,
};

const state = {
  files: [],            // { name, path, file, size }
  filteredIndices: [],
  activeIndex: -1,
  textureUrlMap: new Map(), // lowercase filename -> objectURL

  // Pinned base character (for animation-only FBX previewing)
  pinnedCharacter: null,    // { name, root, rawBuffer }

  // Active scene objects
  currentRoot: null,
  skeletonHelper: null,
  jointMarkersGroup: null,
  mixer: null,
  clips: [],
  activeAction: null,
  activeClipIndex: 0,
  isPlaying: true,
  isScrubbing: false,
  playbackSpeed: 1.0,
  loop: true,

  // View toggles
  showSkeleton: false,
  autoSkeletonForced: false,
  wireframe: false,
  clayMode: false,
  showGrid: true,
  lockCamera: false,
  originalMaterials: new Map(),
};

// --- DOM References ---
const dom = {
  canvas: document.getElementById('viewport'),
  viewportWrap: document.getElementById('viewportWrap'),
  dropOverlay: document.getElementById('dropOverlay'),
  statusToast: document.getElementById('statusToast'),

  btnOpenFolder: document.getElementById('btnOpenFolder'),
  btnOpenFiles: document.getElementById('btnOpenFiles'),
  btnDropFolder: document.getElementById('btnDropFolder'),
  btnDropFiles: document.getElementById('btnDropFiles'),
  btnPinCharacter: document.getElementById('btnPinCharacter'),
  pinCharacterLabel: document.getElementById('pinCharacterLabel'),
  btnClearCharacter: document.getElementById('btnClearCharacter'),

  inputFolder: document.getElementById('inputFolder'),
  inputFiles: document.getElementById('inputFiles'),
  inputCharacter: document.getElementById('inputCharacter'),

  fileCount: document.getElementById('fileCount'),
  fileList: document.getElementById('fileList'),
  searchInput: document.getElementById('searchInput'),
  btnPrevFile: document.getElementById('btnPrevFile'),
  btnNextFile: document.getElementById('btnNextFile'),

  statName: document.getElementById('statName'),
  statMeshes: document.getElementById('statMeshes'),
  statBones: document.getElementById('statBones'),
  statTris: document.getElementById('statTris'),
  statClips: document.getElementById('statClips'),
  statDuration: document.getElementById('statDuration'),

  btnSkeleton: document.getElementById('btnSkeleton'),
  btnWireframe: document.getElementById('btnWireframe'),
  btnClay: document.getElementById('btnClay'),
  btnGrid: document.getElementById('btnGrid'),
  btnLockCam: document.getElementById('btnLockCam'),
  btnFrame: document.getElementById('btnFrame'),
  bgSelect: document.getElementById('bgSelect'),

  btnPlayPause: document.getElementById('btnPlayPause'),
  btnRestart: document.getElementById('btnRestart'),
  clipSelect: document.getElementById('clipSelect'),
  scrubber: document.getElementById('scrubber'),
  timeDisplay: document.getElementById('timeDisplay'),
  speedSelect: document.getElementById('speedSelect'),
  chkLoop: document.getElementById('chkLoop'),
};

// --- Three.js Scene Setup ---
const renderer = new THREE.WebGLRenderer({
  canvas: dom.canvas,
  antialias: true,
  powerPreference: 'high-performance',
});
renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
renderer.shadowMap.enabled = true;
renderer.shadowMap.type = THREE.PCFSoftShadowMap;
renderer.outputColorSpace = THREE.SRGBColorSpace;
renderer.toneMapping = THREE.ACESFilmicToneMapping;
renderer.toneMappingExposure = 1.05;

const scene = new THREE.Scene();
scene.background = new THREE.Color(BG_PRESETS.dark);

const camera = new THREE.PerspectiveCamera(45, 1, 0.05, 5000);
camera.position.set(2.5, 1.8, 3.5);

const controls = new OrbitControls(camera, renderer.domElement);
controls.enableDamping = true;
controls.dampingFactor = 0.08;
controls.target.set(0, 0.9, 0);

// Studio 3-point + hemisphere lighting
const hemiLight = new THREE.HemisphereLight(0xffffff, 0x3b4254, 1.15);
scene.add(hemiLight);

const keyLight = new THREE.DirectionalLight(0xffffff, 2.0);
keyLight.position.set(5, 10, 7);
keyLight.castShadow = true;
keyLight.shadow.mapSize.set(2048, 2048);
scene.add(keyLight);

const rimLight = new THREE.DirectionalLight(0x9bb8ff, 0.85);
rimLight.position.set(-6, 5, -7);
scene.add(rimLight);

let gridHelper = new THREE.GridHelper(10, 20, 0x4b556e, 0x262c3b);
scene.add(gridHelper);

const clayMaterial = new THREE.MeshStandardMaterial({
  color: 0xb8c2d4,
  roughness: 0.55,
  metalness: 0.08,
});

// Shared LoadingManager resolving dropped external textures or falling back cleanly
const loadingManager = new THREE.LoadingManager();
loadingManager.setURLModifier((url) => {
  if (!url || url.startsWith('blob:') || url.startsWith('data:')) {
    return url;
  }
  const cleanName = decodeURIComponent(url.split(/[\\/]/).pop().split('?')[0]).toLowerCase();
  if (state.textureUrlMap.has(cleanName)) {
    return state.textureUrlMap.get(cleanName);
  }
  return FALLBACK_TEXTURE_URI;
});

const fbxLoader = new FBXLoader(loadingManager);

// --- Resize Handling ---
function handleResize() {
  const width = dom.viewportWrap.clientWidth || 1;
  const height = dom.viewportWrap.clientHeight || 1;
  camera.aspect = width / height;
  camera.updateProjectionMatrix();
  renderer.setSize(width, height, false);
}
window.addEventListener('resize', handleResize);
new ResizeObserver(handleResize).observe(dom.viewportWrap);
handleResize();

// --- Toast Notifications ---
let toastTimer = null;
function showToast(message, isError = false, duration = 3500) {
  clearTimeout(toastTimer);
  dom.statusToast.textContent = message;
  dom.statusToast.classList.toggle('error', isError);
  dom.statusToast.classList.remove('hidden');
  if (duration > 0) {
    toastTimer = setTimeout(() => {
      dom.statusToast.classList.add('hidden');
    }, duration);
  }
}

function hideToast() {
  clearTimeout(toastTimer);
  dom.statusToast.classList.add('hidden');
}

// --- Cleanup / Disposal ---
function disposeCurrentModel() {
  if (state.mixer) {
    state.mixer.stopAllAction();
    state.mixer = null;
  }
  state.activeAction = null;
  state.clips = [];

  if (state.skeletonHelper) {
    scene.remove(state.skeletonHelper);
    state.skeletonHelper.geometry?.dispose();
    state.skeletonHelper.material?.dispose();
    state.skeletonHelper = null;
  }

  if (state.jointMarkersGroup) {
    state.jointMarkersGroup.traverse((obj) => {
      if (obj.isMesh) {
        obj.geometry?.dispose();
        obj.material?.dispose();
      }
    });
    scene.remove(state.jointMarkersGroup);
    state.jointMarkersGroup = null;
  }

  if (state.currentRoot) {
    scene.remove(state.currentRoot);
    state.currentRoot.traverse((obj) => {
      if (obj.geometry) obj.geometry.dispose();
      const mats = Array.isArray(obj.material) ? obj.material : obj.material ? [obj.material] : [];
      for (const m of mats) {
        for (const key of Object.keys(m)) {
          if (m[key] && m[key].isTexture) {
            m[key].dispose();
          }
        }
        m.dispose();
      }
    });
    state.currentRoot = null;
  }

  state.originalMaterials.clear();
}

// --- Bounds Calculation (handles both Meshes and Bone-only rigs) ---
function computeModelBounds(root) {
  root.updateMatrixWorld(true);
  const box = new THREE.Box3();
  let hasMeshBounds = false;

  root.traverse((obj) => {
    if (obj.isMesh && obj.geometry) {
      if (obj.isSkinnedMesh && obj.skeleton) {
        obj.skeleton.bones.forEach((b) => {
          const p = new THREE.Vector3();
          b.getWorldPosition(p);
          box.expandByPoint(p);
        });
      }
      const meshBox = new THREE.Box3().setFromObject(obj);
      if (!meshBox.isEmpty()) {
        box.union(meshBox);
        hasMeshBounds = true;
      }
    }
  });

  if (!hasMeshBounds || box.isEmpty()) {
    const pos = new THREE.Vector3();
    root.traverse((obj) => {
      if (obj !== root) {
        obj.getWorldPosition(pos);
        box.expandByPoint(pos);
      }
    });
  }

  if (box.isEmpty()) {
    box.set(new THREE.Vector3(-1, 0, -1), new THREE.Vector3(1, 2, 1));
  }

  return box;
}

function updateGridForBounds(box) {
  const size = box.getSize(new THREE.Vector3());
  const maxDim = Math.max(size.x, size.y, size.z, 0.5);
  const gridSize = Math.pow(10, Math.ceil(Math.log10(maxDim * 2.2)));

  scene.remove(gridHelper);
  gridHelper.geometry.dispose();
  if (Array.isArray(gridHelper.material)) {
    gridHelper.material.forEach((m) => m.dispose());
  } else {
    gridHelper.material.dispose();
  }

  const isLight = dom.bgSelect.value === 'light';
  gridHelper = new THREE.GridHelper(
    gridSize,
    20,
    isLight ? 0x7b8599 : 0x4b556e,
    isLight ? 0xb4bccb : 0x262c3b
  );
  gridHelper.position.y = box.min.y;
  gridHelper.visible = state.showGrid;
  scene.add(gridHelper);

  // Adjust directional shadow camera & frustum to model scale
  keyLight.position.set(maxDim * 2, maxDim * 3.5, maxDim * 2.5);
  const d = maxDim * 1.5;
  keyLight.shadow.camera.left = -d;
  keyLight.shadow.camera.right = d;
  keyLight.shadow.camera.top = d;
  keyLight.shadow.camera.bottom = -d;
  keyLight.shadow.camera.near = maxDim * 0.05;
  keyLight.shadow.camera.far = maxDim * 15;
  keyLight.shadow.camera.updateProjectionMatrix();
}

function frameModel(force = false) {
  if (!state.currentRoot) return;
  const box = computeModelBounds(state.currentRoot);
  updateGridForBounds(box);

  if (state.lockCamera && !force) return;

  const size = box.getSize(new THREE.Vector3());
  const center = box.getCenter(new THREE.Vector3());
  const maxDim = Math.max(size.x, size.y, size.z, 0.1);

  const fovRad = THREE.MathUtils.degToRad(camera.fov);
  const dist = (maxDim / 2) / Math.tan(fovRad / 2) * 1.45;

  camera.near = Math.max(0.001, dist * 0.002);
  camera.far = Math.max(5000, dist * 40);
  camera.updateProjectionMatrix();

  controls.target.copy(center);
  camera.position.set(
    center.x + dist * 0.55,
    center.y + dist * 0.35,
    center.z + dist * 0.85
  );
  controls.update();
}

// --- Bone Name Remapping (for Pinned Character + Animation-only FBX) ---
function normalizeBoneName(name) {
  return name
    .replace(/^.*[:|\/]/, '')
    .replace(/^mixamorig\d*/i, '')
    .toLowerCase()
    .trim();
}

function bindClipToTarget(clip, targetRoot) {
  const exactNodes = new Set();
  const normalizedMap = new Map();

  targetRoot.traverse((obj) => {
    if (obj.name) {
      exactNodes.add(obj.name);
      const norm = normalizeBoneName(obj.name);
      if (norm && !normalizedMap.has(norm)) {
        normalizedMap.set(norm, obj.name);
      }
    }
  });

  // Check exact match rate first
  let exactHits = 0;
  for (const track of clip.tracks) {
    const parsed = THREE.PropertyBinding.parseTrackName(track.name);
    if (parsed?.nodeName && exactNodes.has(parsed.nodeName)) exactHits++;
  }
  if (exactHits > 0 || normalizedMap.size === 0) {
    return clip;
  }

  // Fallback: remap tracks by normalized bone leaf name
  const cloned = clip.clone();
  for (const track of cloned.tracks) {
    const parsed = THREE.PropertyBinding.parseTrackName(track.name);
    const rawNode = parsed?.nodeName;
    if (!rawNode) continue;
    const dotIdx = track.name.indexOf(rawNode) + rawNode.length;
    const prop = track.name.slice(dotIdx);
    const norm = normalizeBoneName(rawNode);
    if (normalizedMap.has(norm)) {
      track.name = normalizedMap.get(norm) + prop;
    }
  }
  return cloned;
}

// --- Material & Helper Application ---
function applyVisualModes() {
  if (!state.currentRoot) return;

  state.currentRoot.traverse((obj) => {
    if (!obj.isMesh) return;

    if (!state.originalMaterials.has(obj)) {
      state.originalMaterials.set(obj, obj.material);
    }

    if (state.clayMode) {
      const m = clayMaterial.clone();
      m.wireframe = state.wireframe;
      obj.material = m;
    } else {
      const orig = state.originalMaterials.get(obj);
      obj.material = orig;
      const mats = Array.isArray(orig) ? orig : [orig];
      mats.forEach((mat) => {
        if (mat) mat.wireframe = state.wireframe;
      });
    }
  });

  const showSkel = state.showSkeleton || state.autoSkeletonForced;
  if (state.skeletonHelper) state.skeletonHelper.visible = showSkel;
  if (state.jointMarkersGroup) state.jointMarkersGroup.visible = showSkel;

  dom.btnSkeleton.classList.toggle('active', showSkel);
  dom.btnWireframe.classList.toggle('active', state.wireframe);
  dom.btnClay.classList.toggle('active', state.clayMode);
  dom.btnGrid.classList.toggle('active', state.showGrid);
  dom.btnLockCam.classList.toggle('active', state.lockCamera);
}

// --- Build Joint Spheres for Rig-only / Bone-only FBX ---
function buildRigVisualizers(root, hasMeshes) {
  const skeletonHelper = new THREE.SkeletonHelper(root);
  skeletonHelper.material.linewidth = 2;
  scene.add(skeletonHelper);
  state.skeletonHelper = skeletonHelper;

  // Compute approximate rig span for joint marker sizing
  const box = computeModelBounds(root);
  const span = Math.max(box.getSize(new THREE.Vector3()).length(), 0.5);
  const jointRadius = span * 0.012;

  const jointsGroup = new THREE.Group();
  const jointGeo = new THREE.SphereGeometry(jointRadius, 10, 10);
  const jointMat = new THREE.MeshStandardMaterial({
    color: 0x4f7cff,
    emissive: 0x1d3b8b,
    roughness: 0.35,
  });

  const animatedNodes = [];
  root.traverse((obj) => {
    if (obj !== root && (obj.isBone || !hasMeshes)) {
      animatedNodes.push(obj);
    }
  });

  for (const node of animatedNodes) {
    const marker = new THREE.Mesh(jointGeo, jointMat);
    marker.userData.targetNode = node;
    jointsGroup.add(marker);
  }

  scene.add(jointsGroup);
  state.jointMarkersGroup = jointsGroup;
}

function syncJointMarkers() {
  if (!state.jointMarkersGroup || !state.jointMarkersGroup.visible) return;
  const pos = new THREE.Vector3();
  for (const marker of state.jointMarkersGroup.children) {
    const target = marker.userData.targetNode;
    if (target) {
      target.getWorldPosition(pos);
      marker.position.copy(pos);
    }
  }
}

// --- Animation Playback Controls ---
function updateTimelineUI() {
  const hasClip = state.clips.length > 0 && state.activeAction;
  dom.btnPlayPause.disabled = !hasClip;
  dom.btnRestart.disabled = !hasClip;
  dom.scrubber.disabled = !hasClip;
  dom.clipSelect.disabled = state.clips.length === 0;

  if (!hasClip) {
    dom.btnPlayPause.textContent = '▶';
    dom.scrubber.value = 0;
    dom.timeDisplay.textContent = '0.00s / 0.00s';
    return;
  }

  const clip = state.clips[state.activeClipIndex];
  const duration = Math.max(clip.duration, 0.0001);
  const current = Math.min(Math.max(state.activeAction.time, 0), duration);

  dom.btnPlayPause.textContent = state.isPlaying ? '⏸' : '▶';
  if (!state.isScrubbing) {
    dom.scrubber.value = (current / duration).toString();
  }
  dom.timeDisplay.textContent = `${current.toFixed(2)}s / ${clip.duration.toFixed(2)}s`;
}

function playClip(index) {
  if (!state.mixer || !state.clips[index]) return;
  state.activeClipIndex = index;
  const clip = state.clips[index];

  state.mixer.stopAllAction();
  const action = state.mixer.clipAction(clip);
  action.reset();
  action.setLoop(state.loop ? THREE.LoopRepeat : THREE.LoopOnce, Infinity);
  action.clampWhenFinished = !state.loop;
  action.timeScale = state.playbackSpeed;
  action.play();

  state.activeAction = action;
  state.isPlaying = true;
  state.mixer.update(0);
  updateTimelineUI();
}

// --- Load & Display FBX ---
async function loadFBXFile(entry) {
  showToast(`Loading ${entry.name}...`, false, 0);
  document.title = `FBX Animation Viewer — ${entry.name}`;
  if (window.chrome?.webview) {
    window.chrome.webview.postMessage({
      type: 'set-title',
      title: `FBX Animation Viewer — ${entry.name}`,
    });
  }

  try {
    const buffer = entry.file
      ? await entry.file.arrayBuffer()
      : await fetch(entry.url).then((res) => {
          if (!res.ok) throw new Error(`HTTP ${res.status}`);
          return res.arrayBuffer();
        });
    const parsedFbx = fbxLoader.parse(buffer, '');

    disposeCurrentModel();

    let usePinned = false;
    let displayRoot = parsedFbx;
    let clips = parsedFbx.animations || [];

    // Count meshes in the loaded FBX
    let loadedMeshCount = 0;
    parsedFbx.traverse((obj) => {
      if (obj.isMesh) loadedMeshCount++;
    });

    // If a base character is pinned and this file has animations, play them on the pinned character
    if (state.pinnedCharacter && clips.length > 0) {
      usePinned = true;
      displayRoot = SkeletonUtils.clone(state.pinnedCharacter.root);
      clips = clips.map((c) => bindClipToTarget(c, displayRoot));
    }

    // Count final stats on displayRoot
    let meshCount = 0;
    let boneCount = 0;
    let triCount = 0;

    displayRoot.traverse((obj) => {
      if (obj.isBone) boneCount++;
      if (obj.isMesh) {
        meshCount++;
        obj.castShadow = true;
        obj.receiveShadow = true;
        const geo = obj.geometry;
        if (geo) {
          triCount += geo.index
            ? Math.floor(geo.index.count / 3)
            : Math.floor((geo.attributes.position?.count || 0) / 3);
        }
      }
    });

    state.currentRoot = displayRoot;
    scene.add(displayRoot);

    // Auto-show skeleton if the FBX is animation-only (0 meshes)
    state.autoSkeletonForced = meshCount === 0;
    buildRigVisualizers(displayRoot, meshCount > 0);

    // Setup animation clips
    state.clips = clips;
    dom.clipSelect.innerHTML = '';

    if (clips.length > 0) {
      clips.forEach((clip, idx) => {
        const opt = document.createElement('option');
        opt.value = idx;
        opt.textContent = `${clip.name || `Clip ${idx + 1}`} (${clip.duration.toFixed(2)}s)`;
        dom.clipSelect.appendChild(opt);
      });
      state.mixer = new THREE.AnimationMixer(displayRoot);
      playClip(0);
    } else {
      const opt = document.createElement('option');
      opt.textContent = 'No animation clips (static mesh)';
      dom.clipSelect.appendChild(opt);
      state.mixer = null;
      state.activeAction = null;
      updateTimelineUI();
    }

    applyVisualModes();
    frameModel(false);
    syncJointMarkers();

    // Update Inspector stats
    dom.statName.textContent = entry.name;
    dom.statName.title = entry.path;
    dom.statMeshes.textContent = usePinned
      ? `${meshCount} (pinned)`
      : `${meshCount}${meshCount === 0 ? ' (rig only)' : ''}`;
    dom.statBones.textContent = boneCount.toLocaleString();
    dom.statTris.textContent = triCount.toLocaleString();
    dom.statClips.textContent = clips.length;
    dom.statDuration.textContent = clips[0] ? `${clips[0].duration.toFixed(2)}s` : '—';

    dom.dropOverlay.classList.add('hidden');
    hideToast();

    if (loadedMeshCount === 0 && !usePinned && clips.length > 0) {
      showToast('Animation-only FBX detected: showing animated skeleton. Tip: Pin a Base Character mesh to preview on a body.', false, 4500);
    }
  } catch (err) {
    console.error(err);
    showToast(`Failed to parse ${entry.name}: ${err?.message || err}`, true, 6000);
  }
}

// --- File List & Navigation ---
function formatBytes(bytes) {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(0)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
}

function renderFileList() {
  const query = dom.searchInput.value.trim().toLowerCase();
  state.filteredIndices = [];

  state.files.forEach((f, idx) => {
    if (!query || f.path.toLowerCase().includes(query)) {
      state.filteredIndices.push(idx);
    }
  });

  dom.fileCount.textContent = state.files.length;
  dom.searchInput.disabled = state.files.length === 0;
  dom.btnPrevFile.disabled = state.files.length < 2;
  dom.btnNextFile.disabled = state.files.length < 2;

  dom.fileList.innerHTML = '';

  if (state.filteredIndices.length === 0) {
    const li = document.createElement('li');
    li.className = 'empty-hint';
    li.textContent = state.files.length === 0
      ? 'No .fbx files loaded yet.'
      : 'No files match your filter.';
    dom.fileList.appendChild(li);
    return;
  }

  for (const idx of state.filteredIndices) {
    const item = state.files[idx];
    const li = document.createElement('li');
    li.className = 'file-item' + (idx === state.activeIndex ? ' active' : '');
    li.title = item.path;

    const nameSpan = document.createElement('span');
    nameSpan.className = 'file-item-name';
    nameSpan.textContent = item.name;

    const metaSpan = document.createElement('span');
    metaSpan.className = 'file-item-meta';
    metaSpan.textContent = formatBytes(item.size);

    li.appendChild(nameSpan);
    li.appendChild(metaSpan);
    li.addEventListener('click', () => selectFile(idx));
    dom.fileList.appendChild(li);
  }

  const activeEl = dom.fileList.querySelector('.file-item.active');
  if (activeEl) activeEl.scrollIntoView({ block: 'nearest' });
}

function selectFile(index) {
  if (index < 0 || index >= state.files.length) return;
  state.activeIndex = index;
  renderFileList();
  loadFBXFile(state.files[index]);
}

function stepFile(delta) {
  if (state.filteredIndices.length === 0) return;
  const pos = state.filteredIndices.indexOf(state.activeIndex);
  const nextPos = pos === -1
    ? 0
    : (pos + delta + state.filteredIndices.length) % state.filteredIndices.length;
  selectFile(state.filteredIndices[nextPos]);
}

function ingestFileList(rawFiles, replace = true) {
  const fbxList = [];
  const texExts = /\.(png|jpe?g|tga|bmp|webp)$/i;

  if (replace) {
    for (const url of state.textureUrlMap.values()) {
      if (url.startsWith('blob:')) URL.revokeObjectURL(url);
    }
    state.textureUrlMap.clear();
  }

  for (const file of rawFiles) {
    const relPath = file.webkitRelativePath || file.relativePath || file.name;
    if (/\.fbx$/i.test(file.name)) {
      fbxList.push({
        name: file.name,
        path: relPath,
        file,
        size: file.size,
      });
    } else if (texExts.test(file.name)) {
      const key = file.name.toLowerCase();
      if (!state.textureUrlMap.has(key)) {
        state.textureUrlMap.set(key, URL.createObjectURL(file));
      }
    }
  }

  if (fbxList.length === 0) {
    showToast('No .fbx files found in the selection.', true);
    return;
  }

  fbxList.sort((a, b) => a.path.localeCompare(b.path, undefined, { numeric: true, sensitivity: 'base' }));

  if (replace) {
    state.files = fbxList;
    state.activeIndex = -1;
  } else {
    state.files = state.files.concat(fbxList);
  }

  renderFileList();
  if (state.activeIndex === -1 || replace) {
    selectFile(0);
  }
}

// --- Recursive Folder Scanning (showDirectoryPicker + Drag&Drop) ---
async function collectFromDirectoryHandle(dirHandle, prefix = '') {
  const files = [];
  for await (const entry of dirHandle.values()) {
    if (entry.kind === 'file') {
      const file = await entry.getFile();
      Object.defineProperty(file, 'relativePath', { value: `${prefix}${entry.name}` });
      files.push(file);
    } else if (entry.kind === 'directory') {
      const nested = await collectFromDirectoryHandle(entry, `${prefix}${entry.name}/`);
      files.push(...nested);
    }
  }
  return files;
}

async function openFolderDialog() {
  if (state.hasDesktopApi) {
    try {
      const res = await fetch('/api/pick-folder', { method: 'POST' });
      if (res.ok) {
        const data = await res.json();
        if (data.cancelled) return;
        if (data.files && data.files.length > 0) {
          applyVirtualFolderPayload(data);
        } else {
          showToast('No .fbx files found in that folder.', true);
        }
        return;
      }
    } catch {
      // Fallback below
    }
  }
  if (window.showDirectoryPicker) {
    try {
      const dirHandle = await window.showDirectoryPicker();
      showToast('Scanning folder for .fbx files...', false, 0);
      const files = await collectFromDirectoryHandle(dirHandle);
      hideToast();
      ingestFileList(files, true);
      return;
    } catch (err) {
      if (err?.name === 'AbortError') return;
      // Fallback to hidden input below if blocked
    }
  }
  dom.inputFolder.value = '';
  dom.inputFolder.click();
}

async function readDroppedEntries(dataTransferItems) {
  const files = [];

  async function walkEntry(entry, prefix = '') {
    if (entry.isFile) {
      const file = await new Promise((resolve, reject) => entry.file(resolve, reject));
      Object.defineProperty(file, 'relativePath', { value: `${prefix}${file.name}` });
      files.push(file);
    } else if (entry.isDirectory) {
      const reader = entry.createReader();
      let batch;
      do {
        batch = await new Promise((resolve, reject) => reader.readEntries(resolve, reject));
        for (const child of batch) {
          await walkEntry(child, `${prefix}${entry.name}/`);
        }
      } while (batch.length > 0);
    }
  }

  const entries = [];
  for (const item of dataTransferItems) {
    const entry = item.webkitGetAsEntry?.();
    if (entry) entries.push(entry);
  }

  for (const entry of entries) {
    await walkEntry(entry);
  }
  return files;
}

// --- Pin Base Character Mesh ---
async function pinBaseCharacter(file) {
  try {
    showToast(`Loading base character: ${file.name}...`, false, 0);
    const buffer = await file.arrayBuffer();
    const root = fbxLoader.parse(buffer, '');
    state.pinnedCharacter = { name: file.name, root };
    dom.pinCharacterLabel.textContent = `Pinned: ${file.name}`;
    dom.btnPinCharacter.classList.add('pinned');
    dom.btnClearCharacter.classList.remove('hidden');
    hideToast();

    if (state.activeIndex >= 0) {
      loadFBXFile(state.files[state.activeIndex]);
    }
  } catch (err) {
    showToast(`Could not pin character: ${err?.message || err}`, true);
  }
}

// --- Event Listeners ---
dom.btnOpenFolder.addEventListener('click', openFolderDialog);
dom.btnDropFolder.addEventListener('click', openFolderDialog);

dom.btnOpenFiles.addEventListener('click', () => {
  dom.inputFiles.value = '';
  dom.inputFiles.click();
});
dom.btnDropFiles.addEventListener('click', () => {
  dom.inputFiles.value = '';
  dom.inputFiles.click();
});

dom.inputFolder.addEventListener('change', (e) => {
  if (e.target.files?.length) ingestFileList(Array.from(e.target.files), true);
});
dom.inputFiles.addEventListener('change', (e) => {
  if (e.target.files?.length) ingestFileList(Array.from(e.target.files), state.files.length === 0);
});

dom.btnPinCharacter.addEventListener('click', () => {
  dom.inputCharacter.value = '';
  dom.inputCharacter.click();
});
dom.inputCharacter.addEventListener('change', (e) => {
  const file = e.target.files?.[0];
  if (file) pinBaseCharacter(file);
});
dom.btnClearCharacter.addEventListener('click', () => {
  state.pinnedCharacter = null;
  dom.pinCharacterLabel.textContent = 'Pin Base Character';
  dom.btnPinCharacter.classList.remove('pinned');
  dom.btnClearCharacter.classList.add('hidden');
  if (state.activeIndex >= 0) loadFBXFile(state.files[state.activeIndex]);
});

// Drag and Drop anywhere
window.addEventListener('dragover', (e) => {
  e.preventDefault();
  dom.viewportWrap.classList.add('drag-over');
});
window.addEventListener('dragleave', (e) => {
  if (e.relatedTarget === null) {
    dom.viewportWrap.classList.remove('drag-over');
  }
});
window.addEventListener('drop', async (e) => {
  e.preventDefault();
  dom.viewportWrap.classList.remove('drag-over');

  if (e.dataTransfer?.items?.length) {
    const files = await readDroppedEntries(e.dataTransfer.items);
    if (files.length) {
      ingestFileList(files, true);
      return;
    }
  }
  if (e.dataTransfer?.files?.length) {
    ingestFileList(Array.from(e.dataTransfer.files), true);
  }
});

// Sidebar nav & search
dom.searchInput.addEventListener('input', renderFileList);
dom.btnPrevFile.addEventListener('click', () => stepFile(-1));
dom.btnNextFile.addEventListener('click', () => stepFile(1));

// Timeline controls
dom.btnPlayPause.addEventListener('click', () => {
  if (!state.activeAction) return;
  state.isPlaying = !state.isPlaying;
  updateTimelineUI();
});

dom.btnRestart.addEventListener('click', () => {
  if (!state.activeAction) return;
  state.activeAction.reset();
  state.activeAction.play();
  state.isPlaying = true;
  state.mixer.update(0);
  updateTimelineUI();
});

dom.clipSelect.addEventListener('change', (e) => {
  playClip(Number(e.target.value));
});

dom.speedSelect.addEventListener('change', (e) => {
  state.playbackSpeed = Number(e.target.value);
  if (state.activeAction) state.activeAction.timeScale = state.playbackSpeed;
});

dom.chkLoop.addEventListener('change', (e) => {
  state.loop = e.target.checked;
  if (state.activeAction) {
    state.activeAction.setLoop(state.loop ? THREE.LoopRepeat : THREE.LoopOnce, Infinity);
    state.activeAction.clampWhenFinished = !state.loop;
    if (state.loop && !state.isPlaying) {
      state.activeAction.paused = false;
    }
  }
});

dom.scrubber.addEventListener('input', (e) => {
  if (!state.mixer || !state.activeAction || !state.clips[state.activeClipIndex]) return;
  state.isScrubbing = true;
  const clip = state.clips[state.activeClipIndex];
  const targetTime = Number(e.target.value) * clip.duration;
  state.activeAction.time = targetTime;
  state.mixer.update(0);
  syncJointMarkers();
  dom.timeDisplay.textContent = `${targetTime.toFixed(2)}s / ${clip.duration.toFixed(2)}s`;
});

dom.scrubber.addEventListener('change', () => {
  state.isScrubbing = false;
});

// HUD toggles
dom.btnSkeleton.addEventListener('click', () => {
  const currentlyVisible = state.showSkeleton || state.autoSkeletonForced;
  state.showSkeleton = !currentlyVisible;
  state.autoSkeletonForced = false;
  applyVisualModes();
});

dom.btnWireframe.addEventListener('click', () => {
  state.wireframe = !state.wireframe;
  applyVisualModes();
});

dom.btnClay.addEventListener('click', () => {
  state.clayMode = !state.clayMode;
  applyVisualModes();
});

dom.btnGrid.addEventListener('click', () => {
  state.showGrid = !state.showGrid;
  gridHelper.visible = state.showGrid;
  applyVisualModes();
});

dom.btnLockCam.addEventListener('click', () => {
  state.lockCamera = !state.lockCamera;
  applyVisualModes();
});

dom.btnFrame.addEventListener('click', () => frameModel(true));

dom.bgSelect.addEventListener('change', (e) => {
  const hex = BG_PRESETS[e.target.value] ?? BG_PRESETS.dark;
  scene.background = new THREE.Color(hex);
  if (state.currentRoot) {
    updateGridForBounds(computeModelBounds(state.currentRoot));
  }
});

// Keyboard shortcuts
window.addEventListener('keydown', (e) => {
  if (document.activeElement === dom.searchInput) {
    if (e.key === 'Escape') dom.searchInput.blur();
    return;
  }

  switch (e.key) {
    case ' ':
      e.preventDefault();
      if (state.activeAction) {
        state.isPlaying = !state.isPlaying;
        updateTimelineUI();
      }
      break;
    case 'ArrowLeft':
    case 'ArrowUp':
      e.preventDefault();
      stepFile(-1);
      break;
    case 'ArrowRight':
    case 'ArrowDown':
      e.preventDefault();
      stepFile(1);
      break;
    case 'f':
    case 'F':
      frameModel(true);
      break;
    case 's':
    case 'S':
      dom.btnSkeleton.click();
      break;
    case 'w':
    case 'W':
      dom.btnWireframe.click();
      break;
    case 'c':
    case 'C':
      dom.btnClay.click();
      break;
    case 'g':
    case 'G':
      dom.btnGrid.click();
      break;
  }
});

// --- Desktop Launcher Bridge (/api/init + SSE /api/events + WebView2) ---
function applyVirtualFolderPayload(msg) {
  if (!msg || msg.type !== 'open-virtual-folder') return;
  if (!msg.files || msg.files.length === 0) return;

  for (const url of state.textureUrlMap.values()) {
    if (url.startsWith('blob:')) URL.revokeObjectURL(url);
  }
  state.textureUrlMap.clear();

  for (const tex of msg.textures || []) {
    state.textureUrlMap.set(tex.name.toLowerCase(), tex.url);
  }

  const fbxList = msg.files.map((f) => ({
    name: f.name,
    path: f.path || f.name,
    size: f.size || 0,
    url: f.url,
  }));

  fbxList.sort((a, b) => a.path.localeCompare(b.path, undefined, { numeric: true, sensitivity: 'base' }));
  state.files = fbxList;

  let targetIdx = 0;
  if (msg.activeName) {
    const found = fbxList.findIndex((f) => f.name.toLowerCase() === msg.activeName.toLowerCase());
    if (found >= 0) targetIdx = found;
  }

  renderFileList();
  selectFile(targetIdx);
}

if (window.chrome?.webview) {
  window.chrome.webview.addEventListener('message', (event) => applyVirtualFolderPayload(event.data));
  window.chrome.webview.postMessage({ type: 'ready' });
} else if (location.protocol === 'http:' || location.protocol === 'https:') {
  fetch('/api/init')
    .then((res) => (res.ok ? res.json() : null))
    .then((msg) => {
      if (msg) {
        state.hasDesktopApi = true;
        applyVirtualFolderPayload(msg);
      }
      const evtSource = new EventSource('/api/events');
      evtSource.addEventListener('open', (e) => {
        try {
          applyVirtualFolderPayload(JSON.parse(e.data));
        } catch {}
      });
    })
    .catch(() => {
      // Running on plain static HTTP server without desktop API — ignore silently
    });
}

// --- Render Loop ---
const clock = new THREE.Clock();
function animate() {
  requestAnimationFrame(animate);

  const delta = Math.min(clock.getDelta(), 0.1);
  if (state.mixer && state.isPlaying && !state.isScrubbing) {
    state.mixer.update(delta);
    updateTimelineUI();
  }

  syncJointMarkers();
  controls.update();
  renderer.render(scene, camera);
}
animate();
