module("luci.controller.gpu-render", package.seeall)

function index()
	entry({"admin", "system", "gpu_render"},
	      template("gpu-render/status"),
	      _("GPU 渲染"), 88).dependent = false
end
