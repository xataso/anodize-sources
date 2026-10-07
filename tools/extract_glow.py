"""Keep only the Android Glow shader from the existing local reference bundle."""
from pathlib import Path
import warnings
import UnityPy

warnings.filterwarnings("ignore", category=UserWarning)
UnityPy.config.FALLBACK_UNITY_VERSION = "2022.3.62f1"
root = Path(__file__).resolve().parents[1]
env = UnityPy.load(str(root / "build/reference-zenin/zenin.bundle"))
shader = next(o for o in env.objects if o.type.name == "Shader" and
              o.read_typetree()["m_ParsedForm"]["m_Name"] == "Zenin/Chams/Glow")
bundle = next(o for o in shader.assets_file.objects.values() if o.type.name == "AssetBundle")
data = bundle.read_typetree()
data["m_Name"] = "anodize_glow"
data["m_AssetBundleName"] = "anodize_glow"
entry = next(v for k, v in data["m_Container"] if k.endswith("/glow.shader"))
entry["preloadIndex"], entry["preloadSize"] = 0, 1
data["m_Container"] = [("assets/anodize/glow.shader", entry)]
data["m_PreloadTable"] = [entry["asset"]]
data["m_Dependencies"] = []
bundle.save_typetree(data)
sf = shader.assets_file
sf.objects = {o.path_id: o for o in (shader, bundle)}
sf.externals = []
parent = sf.parent
parent.files = {name: file for name, file in parent.files.items() if file is sf}
output = root / "app/src/main/assets/anodize_glow.bundle"
output.write_bytes(parent.save(packer="lz4"))
check = UnityPy.load(str(output))
assert sorted(o.type.name for o in check.objects) == ["AssetBundle", "Shader"]
sd = next(o.read_typetree() for o in check.objects if o.type.name == "Shader")
assert sd["platforms"] == [9, 18] and not sd["m_Dependencies"]
assert sd["m_ParsedForm"]["m_Name"] == "Zenin/Chams/Glow"
print(f"Verified standalone GLES3/Vulkan Glow bundle: {output.stat().st_size} bytes")
