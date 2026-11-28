#include "SkShape.h"

namespace sc::Adobe {
    SkPath& SkShape::GetPath(const SkMatrix* matrix) const {
        if (m_path)
            return *m_path;

        SkPathBuilder builder;
        builder.setFillType(fillType);
        for (const auto& hole : holes) {
            SkPath hole_path = hole;
            hole_path.setFillType(SkPathFillType::kWinding);
            builder.addPath(hole_path);
        }
        builder.addPath(contour);

        m_path = wk::CreateRef<SkPath>(builder.detach(matrix));
        return *m_path;
    }

}
